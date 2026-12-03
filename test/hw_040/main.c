#include <picofuse/hid.h>
#include <picofuse/hw.h>
#include <picofuse/sys.h>
#include <test/test.h>
#if defined(SYSTEM_NAME_PICO)
#include <hardware/gpio.h>
#include <hardware/structs/io_bank0.h>
#endif

// hw_gpio_set_callback(): a callback for each pin. Everywhere, a NULL pin's
// refused. On a Pico, with nothing attached to GP2 and GP3, a pin's pulled
// down and up again, which its edges follow: each pin's callback is called
// for its own edges, with its own userdata; one which is stopped isn't; one
// set while the pin's an output is called once it's an input again; a HID
// button's presses and releases arrive as its key, those close together only
// once it's not debounced; and one set on the second core, and stopped on the
// first, no longer interrupts the second. Elsewhere, setting and stopping one
// on a pin, if there's GPIO.

#define PIN_A 2 // on a Pico, which doesn't use them
#define PIN_B 3
#define PIN_HOST 0 // elsewhere, as hw_001 uses, which a Raspberry Pi doesn't
#define SETTLE_MS 30 // longer than HID's debounce
#define QUICK_MS 5   // shorter

typedef struct {
  hw_gpio_t *gpio;
  volatile unsigned rising, falling;
  hw_gpio_t *volatile last;
} _edges_t;

static void _callback(hw_gpio_t *gpio, hw_gpio_event_t event, void *userdata) {
  _edges_t *edges = userdata;
  edges->last = gpio;
  if ((event & hw_gpio_rising) != 0) {
    edges->rising++;
  }
  if ((event & hw_gpio_falling) != 0) {
    edges->falling++;
  }
}

#if defined(SYSTEM_NAME_PICO)
// With nothing attached, pulled up it's high, and pulled down, low
static void _flip_ms(uint8_t pin, bool low, uint32_t ms) {
  gpio_set_pulls(pin, !low, low);
  sys_sleep_ms(ms);
}

static void _flip(uint8_t pin, bool low) {
  _flip_ms(pin, low, SETTLE_MS);
}

// The states of a HID button's key events, up to two, in the order they came
static int _keys(sys_event_queue_t *queue, hid_t *hid, hid_state_t states[2]) {
  int n = 0;
  sys_event_t event;
  while (n < 2 && (event = sys_event_queue_timed_pop(queue, 100)) != NULL) {
    if (hid_event_owned(hid, event)) {
      hid_event_t *e = (hid_event_t *)event;
      if (e->type == hid_event_type_keycode && e->data.keycode.keycode == KEYCODE_A) {
        states[n++] = e->data.keycode.state;
      }
      hid_event_free(e);
    }
  }
  return n;
}

static void _test_edges(void) {
  _edges_t a = {0}, b = {0};
  a.gpio = hw_gpio_init(0, PIN_A, hw_gpio_pullup);
  b.gpio = hw_gpio_init(0, PIN_B, hw_gpio_pullup);
  test_assert(a.gpio != NULL && b.gpio != NULL);
  test_assert(hw_gpio_set_callback(a.gpio, _callback, &a));
  test_assert(hw_gpio_set_callback(b.gpio, _callback, &b));

  // Each pin's own
  _flip(PIN_A, true);
  _flip(PIN_A, false);
  test_assert(a.falling == 1 && a.rising == 1 && a.last == a.gpio);
  test_assert(b.falling == 0 && b.rising == 0);
  _flip(PIN_B, true);
  _flip(PIN_B, false);
  test_assert(b.falling == 1 && b.rising == 1 && b.last == b.gpio);
  test_assert(a.falling == 1 && a.rising == 1);

  // Stopped, it isn't called
  test_assert(hw_gpio_set_callback(a.gpio, NULL, NULL));
  _flip(PIN_A, true);
  _flip(PIN_A, false);
  test_assert(a.falling == 1 && a.rising == 1);

  // Kept while it's an output, and called once it's an input again
  hw_gpio_set_mode(b.gpio, hw_gpio_output);
  hw_gpio_set_mode(b.gpio, hw_gpio_pullup);
  sys_sleep_ms(SETTLE_MS);
  unsigned before = b.falling;
  _flip(PIN_B, true);
  _flip(PIN_B, false);
  test_assert(b.falling == before + 1);

  hw_gpio_deinit(a.gpio);
  hw_gpio_deinit(b.gpio);
}

// Whether a pin's edges interrupt a core
static bool _interrupts(uint8_t pin, uint core) {
  io_bank0_irq_ctrl_hw_t *ctrl =
      core != 0 ? &io_bank0_hw->proc1_irq_ctrl : &io_bank0_hw->proc0_irq_ctrl;
  return (ctrl->inte[pin / 8] >> (4 * (pin % 8)) & (GPIO_IRQ_EDGE_RISE | GPIO_IRQ_EDGE_FALL)) != 0;
}

typedef struct {
  _edges_t *edges;
  sys_waitgroup_t *wg;
} _on_core_t;

static void _set_on_core(void *arg) {
  _on_core_t *on = arg;
  test_assert(hw_gpio_set_callback(on->edges->gpio, _callback, on->edges));
  sys_waitgroup_done(on->wg);
}

// Set on the second core, and stopped on the first
static void _test_other_core(void) {
  _edges_t a = {0};
  a.gpio = hw_gpio_init(0, PIN_A, hw_gpio_pullup);
  test_assert(a.gpio != NULL);
  _on_core_t on = {.edges = &a, .wg = sys_waitgroup_init()};
  test_assert(on.wg != NULL);
  sys_waitgroup_add(on.wg, 1);
  test_assert(sys_thread_create_on_core(_set_on_core, &on, 1));
  sys_waitgroup_wait(on.wg);
  sys_waitgroup_deinit(on.wg);
  test_assert(_interrupts(PIN_A, 1) && !_interrupts(PIN_A, 0));
  _flip(PIN_A, true);
  _flip(PIN_A, false);
  test_assert(a.falling == 1 && a.rising == 1);

  test_assert(hw_gpio_set_callback(a.gpio, NULL, NULL));
  test_assert(!_interrupts(PIN_A, 1) && !_interrupts(PIN_A, 0));
  _flip(PIN_A, true);
  _flip(PIN_A, false);
  test_assert(a.falling == 1 && a.rising == 1);
  hw_gpio_deinit(a.gpio);
}

// A HID button, pressed low, on its own pin's callback
static void _test_hid(void) {
  sys_event_queue_t *queue = sys_event_queue_init(8);
  test_assert(queue != NULL);
  hid_t *hid = hid_init(queue);
  test_assert(hid != NULL);
  hid_gpio_config_t config = {.mode = hw_gpio_pullup, .invert = true};
  hid_device_t *button = hid_register_gpio(hid, PIN_A, KEYCODE_A, &config, NULL);
  test_assert(button != NULL);

  _flip(PIN_A, true);
  _flip(PIN_A, false);
  hid_state_t states[2];
  test_assert(_keys(queue, hid, states) == 2);
  test_assert((states[0] & hid_state_on) != 0);
  test_assert((states[1] & hid_state_on) == 0);

  // Pressed and released quickly, which is only a press while it's debounced, and
  // both when it isn't
  _flip_ms(PIN_A, true, QUICK_MS);
  _flip(PIN_A, false);
  test_assert(_keys(queue, hid, states) == 1 && (states[0] & hid_state_on) != 0);
  test_assert(hid_deregister(hid, button));
  config.debounce_ms = HID_GPIO_DEBOUNCE_NONE;
  test_assert(hid_register_gpio(hid, PIN_A, KEYCODE_A, &config, NULL) != NULL);
  _flip_ms(PIN_A, true, QUICK_MS);
  _flip(PIN_A, false);
  test_assert(_keys(queue, hid, states) == 2);
  test_assert((states[0] & hid_state_on) != 0 && (states[1] & hid_state_on) == 0);

  hid_deinit(hid);
  sys_event_queue_deinit(queue);
}
#endif

test_main_hw(0) {
  test_assert(!hw_gpio_set_callback(NULL, _callback, NULL));
#if defined(SYSTEM_NAME_PICO)
  _test_edges();
  _test_hid();
  _test_other_core();
#else
  if (hw_gpio_count(0) == 0) {
    return;
  }
  _edges_t a = {0};
  a.gpio = hw_gpio_init(0, PIN_HOST, hw_gpio_pullup);
  test_assert(a.gpio != NULL);
  test_assert(hw_gpio_set_callback(a.gpio, _callback, &a));
  test_assert(hw_gpio_set_callback(a.gpio, NULL, NULL));
  test_assert(hw_gpio_set_callback(a.gpio, _callback, &a));
  hw_gpio_deinit(a.gpio);
#endif
}

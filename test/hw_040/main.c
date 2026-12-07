#include <picofuse/hid.h>
#include <picofuse/hw.h>
#include <picofuse/sys.h>
#include <test/test.h>
#if defined(SYSTEM_NAME_PICO)
#include <hardware/gpio.h>
#include <hardware/structs/io_bank0.h>
#include <hardware/timer.h>
#endif

// hw_gpio_set_callback(): a callback for each pin. Everywhere, a NULL pin's
// refused. On a Pico, with nothing attached to GP2 and GP3, a pin's pulled
// down and up again, which its edges follow: each pin's callback is called
// for its own edges, with its own userdata; one which is stopped isn't; one
// set while the pin's an output is called once it's an input again; a HID
// button's presses and releases arrive as its key, those close together only
// once it's not debounced, or once the pin's read again by hid_poll(), and a
// held one's repeats; and one set on the second core, and stopped on the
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
// With nothing attached, pulled up it's high, and pulled down, low. On an
// RP2350, a pad's input holds a pin which was high against its pull-down
// (erratum RP2350-E9), so its input's off until the pull's taken it low
static void _flip_ms(uint8_t pin, bool low, uint32_t ms) {
#if PICO_RP2350
  if (low) {
    gpio_set_input_enabled(pin, false);
    gpio_set_pulls(pin, false, true);
    busy_wait_us(20);
    gpio_set_input_enabled(pin, true);
    sys_sleep_ms(ms);
    return;
  }
#endif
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

// Polls HID for a while, as a run loop does, counting a HID button's key events:
// presses, repeats and releases, and whether a release was the last. There's
// one button at a time, so its key isn't checked.
typedef struct {
  int pressed, repeated, released;
  bool released_last;
} _counts_t;

static _counts_t _poll_ms(sys_event_queue_t *queue, hid_t *hid, uint32_t ms) {
  _counts_t counts = {0};
  uint64_t until = sys_timestamp_ms() + ms;
  do {
    hid_poll(hid);
    sys_event_t event;
    while ((event = sys_event_queue_try_pop(queue)) != NULL) {
      if (hid_event_owned(hid, event)) {
        hid_event_t *e = (hid_event_t *)event;
        if (e->type == hid_event_type_keycode) {
          hid_state_t state = e->data.keycode.state;
          if ((state & hid_state_repeat) != 0) {
            counts.repeated++;
          } else if ((state & hid_state_on) != 0) {
            counts.pressed++;
          } else {
            counts.released++;
          }
          counts.released_last = (state & hid_state_on) == 0;
        }
        hid_event_free(e);
      }
    }
    sys_sleep_ms(5);
  } while (sys_timestamp_ms() < until);
  return counts;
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

  // Its class is unknown, unless its config says what it is
  hid_class_t hid_class = hid_class_joystick;
  test_assert(hid_device_info(button, NULL, NULL, NULL, &hid_class) &&
              hid_class == hid_class_unknown);
  test_assert(hid_deregister(hid, button));
  config.hid_class = hid_class_joystick;
  button = hid_register_gpio(hid, PIN_A, KEYCODE_A, &config, NULL);
  test_assert(button != NULL);
  test_assert(hid_device_info(button, NULL, NULL, NULL, &hid_class) &&
              hid_class == hid_class_joystick);

  _flip(PIN_A, true);
  _flip(PIN_A, false);
  hid_state_t states[2];
  test_assert(_keys(queue, hid, states) == 2);
  test_assert((states[0] & hid_state_on) != 0);
  test_assert((states[1] & hid_state_on) == 0);

  // Pressed and released quickly: the release is an edge ignored as bounce, so
  // it's only a press, until HID's polled once the bouncing's over, when the pin's
  // read, and it's released too
  _flip_ms(PIN_A, true, QUICK_MS);
  _flip(PIN_A, false);
  test_assert(_keys(queue, hid, states) == 1 && (states[0] & hid_state_on) != 0);
  _counts_t counts = _poll_ms(queue, hid, SETTLE_MS);
  test_assert(counts.pressed == 0 && counts.released == 1 && counts.repeated == 0);

  // Without a repeat interval, a held button doesn't repeat
  _flip_ms(PIN_A, true, 0);
  counts = _poll_ms(queue, hid, 700);
  test_assert(counts.pressed == 1 && counts.repeated == 0 && counts.released == 0);
  _flip_ms(PIN_A, false, 0);
  counts = _poll_ms(queue, hid, SETTLE_MS);
  test_assert(counts.released == 1 && counts.repeated == 0);
  test_assert(hid_deregister(hid, button));

  // With one, held for 400ms, it repeats from 200ms every 50ms, about 4 times
  config.repeat_interval_ms = 50;
  config.repeat_delay_ms = 200;
  button = hid_register_gpio(hid, PIN_A, KEYCODE_A, &config, NULL);
  test_assert(button != NULL);
  _flip_ms(PIN_A, true, 0);
  counts = _poll_ms(queue, hid, 400);
  test_assert(counts.pressed == 1 && counts.repeated >= 3 && counts.repeated <= 5);
  _flip_ms(PIN_A, false, 0);
  counts = _poll_ms(queue, hid, 200);
  test_assert(counts.released == 1 && counts.repeated == 0 && counts.released_last);

  // Its delay's 500ms without one: none by 400ms
  config.repeat_delay_ms = 0;
  test_assert(hid_deregister(hid, button));
  button = hid_register_gpio(hid, PIN_A, KEYCODE_A, &config, NULL);
  test_assert(button != NULL);
  _flip_ms(PIN_A, true, 0);
  counts = _poll_ms(queue, hid, 400);
  test_assert(counts.pressed == 1 && counts.repeated == 0);
  counts = _poll_ms(queue, hid, 300);
  test_assert(counts.repeated >= 2);
  _flip_ms(PIN_A, false, 0);
  counts = _poll_ms(queue, hid, SETTLE_MS);
  test_assert(counts.released == 1 && counts.released_last);
  test_assert(hid_deregister(hid, button));

  // Caps Lock toggles once a press, so it doesn't repeat, even with an interval
  button = hid_register_gpio(hid, PIN_A, KEYCODE_CAPSLOCK, &config, NULL);
  test_assert(button != NULL);
  _flip_ms(PIN_A, true, 0);
  counts = _poll_ms(queue, hid, 700);
  test_assert(counts.pressed == 1 && counts.repeated == 0);
  _flip_ms(PIN_A, false, 0);
  counts = _poll_ms(queue, hid, SETTLE_MS);
  test_assert(counts.released == 1);
  config.repeat_interval_ms = 0;
  test_assert(hid_deregister(hid, button));

  // Both edges of a quick press, when it isn't debounced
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

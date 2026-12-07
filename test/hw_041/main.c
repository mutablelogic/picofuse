#include <picofuse/hw.h>
#include <picofuse/sys.h>
#include <test/test.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Infrared: refused without a pin, or with the same one twice, and
// elsewhere than a Pico. On a Pico, with nothing attached to GP2 and GP3:
// a receiver's pin is pulled up, and its edges, made by switching its pull,
// are marks and spaces as long as they were, then a timeout, with no space
// reported after a timeout; transmitting takes as long as its durations,
// and leaves the LED's pin low, whichever it ends on; deinitializing
// releases the pins; and the pool has HW_INFRARED_CAPACITY handles. On
// Linux, with rc-loopback's LIRC device at /dev/lirc0 ("sudo modprobe
// rc-loopback"), or LIRC_DEVICE, which is one known to receive what it
// sends: what's sent is received, then a timeout, and the gap after it
// isn't a space. Other devices don't, so aren't used.

#if defined(SYSTEM_NAME_PICO)
#include <hardware/gpio.h>
#include <hardware/irq.h>
#include <hardware/pio.h>
#include <hardware/structs/timer.h>
#include <pico/time.h>
#define PIN_RX 2
#define PIN_TX 3
#define MARK_US 5000
#define SPACE_US 3000
#define TIMEOUT_US 20000
#define SLACK_US 100 // between a pull's switched, and the CPU's timing of it

// Whether any PIO's second interrupt, which receivers use, has a handler
static bool pio_irq_handled(void) {
  for (uint i = 0; i < NUM_PIOS; i++) {
    if (irq_has_handler((uint)pio_get_irq_num(pio_get_instance(i), 1))) {
      return true;
    }
  }
  return false;
}

static void someone_elses(void) {}
#else
#define PIN_RX 0
#endif

#define EVENTS 16

typedef struct {
  hw_infrared_event_t event[EVENTS];
  uint32_t duration_us[EVENTS];
  sys_atomic_t count;
} events_t;

static void on_event(hw_infrared_t *ir, hw_infrared_event_t event, uint32_t duration_us,
                     void *userdata) {
  (void)ir;
  events_t *e = userdata;
  uint32_t i = sys_atomic_get(&e->count);
  if (i < EVENTS) {
    e->event[i] = event;
    e->duration_us[i] = duration_us;
    sys_atomic_set(&e->count, i + 1);
  }
}

#if defined(SYSTEM_NAME_PICO)
// With nothing attached, pulled down it's low, which is a mark. Returns how
// long it was the other way, by the CPU's timer, then waits. On an RP2350,
// a pad's input holds a pin which was high against its pull-down (erratum
// RP2350-E9), so its input's off until the pull's taken it low
static uint64_t _since;
static uint32_t set_mark(bool mark, uint32_t then_us) {
  uint64_t now = time_us_64();
  uint32_t lasted = (uint32_t)(now - _since);
#if PICO_RP2350
  if (mark) {
    gpio_set_input_enabled(PIN_RX, false);
    gpio_set_pulls(PIN_RX, false, true);
    busy_wait_us(20);
    gpio_set_input_enabled(PIN_RX, true);
  } else {
    gpio_set_pulls(PIN_RX, true, false);
  }
#else
  gpio_set_pulls(PIN_RX, !mark, mark);
#endif
  _since = now;
  busy_wait_us(then_us);
  return lasted;
}

static bool about(uint32_t measured, uint32_t expected) {
  return measured + SLACK_US >= expected && measured <= expected + SLACK_US;
}

// How long a transmission takes, in microseconds, or 0 if it fails
static uint64_t transmit_us(hw_infrared_t *ir, const uint32_t *durations, size_t count) {
  uint64_t start = time_us_64();
  if (!hw_infrared_transmit(ir, durations, count)) {
    return 0;
  }
  return time_us_64() - start;
}
#endif

#if defined(SYSTEM_NAME_LINUX)
// Waits for a timeout, or for so long
static void wait_timeout(events_t *e) {
  for (int i = 0; i < 100; i++) {
    uint32_t n = sys_atomic_get(&e->count);
    if (n > 0 && e->event[n - 1] == hw_infrared_event_timeout) {
      return;
    }
    sys_sleep_ms(10);
  }
}

// Whether a LIRC device's rc-loopback's, which receives what it sends, as
// a real one doesn't, unless it's pointed at itself
static bool is_loopback(const char *uevent) {
  FILE *f = fopen(uevent, "r");
  if (f == NULL) {
    return false;
  }
  char line[128];
  bool loopback = false;
  while (!loopback && fgets(line, sizeof(line), f) != NULL) {
    loopback = strcmp(line, "DRV_NAME=rc-loopback\n") == 0;
  }
  fclose(f);
  return loopback;
}

// What's sent is received, as long as it was, to within what the kernel
// rounds it to, on rc-loopback, or on LIRC_DEVICE, which is one that's
// known to receive what it sends
static void test_device(void) {
  test_assert(hw_infrared_init_device("/dev/lirc-none", NULL, NULL) == NULL);
  const char *path = getenv("LIRC_DEVICE");
  if (path == NULL && is_loopback("/sys/class/lirc/lirc0/device/uevent")) {
    path = "/dev/lirc0";
  }
  if (path == NULL) {
    sys_printf("hw_041: no rc-loopback at /dev/lirc0, or LIRC_DEVICE, so not that\n");
    return;
  }
  hw_infrared_config_t config = {.timeout_us = 20000};
  hw_infrared_t *ir = hw_infrared_init_device(path, path, &config);
  test_assert(ir != NULL);
  test_assert(hw_infrared_can_receive(ir) && hw_infrared_can_send(ir));

  events_t e = {0};
  test_assert(hw_infrared_set_callback(ir, on_event, &e));
  const uint32_t nec[] = {9000, 4500, 560, 560, 560, 1690, 560};
  test_assert(hw_infrared_transmit(ir, nec, 7));
  wait_timeout(&e);
  test_assert(sys_atomic_get(&e.count) == 8);
  for (size_t i = 0; i < 7; i++) {
    test_assert(e.event[i] == (i % 2 == 0 ? hw_infrared_event_mark : hw_infrared_event_space));
    test_assert(e.duration_us[i] + 100 >= nec[i] && e.duration_us[i] <= nec[i] + 100);
  }
  test_assert(e.event[7] == hw_infrared_event_timeout);

  // Ending on a space, which is waited out, not sent; and after the
  // timeout, the next mark has no space before it
  sys_atomic_set(&e.count, 0);
  uint64_t start = sys_timestamp_ms();
  test_assert(hw_infrared_transmit(ir, nec, 6));
  test_assert(sys_timestamp_ms() - start >= 16);
  wait_timeout(&e);
  test_assert(sys_atomic_get(&e.count) == 6);
  test_assert(e.event[0] == hw_infrared_event_mark);
  test_assert(e.event[4] == hw_infrared_event_mark);
  test_assert(e.event[5] == hw_infrared_event_timeout);

  // The pool, once it's full
  hw_infrared_t *more[HW_INFRARED_CAPACITY] = {NULL};
  for (size_t i = 0; i + 1 < HW_INFRARED_CAPACITY; i++) {
    more[i] = hw_infrared_init_device(path, NULL, NULL);
    test_assert(more[i] != NULL);
  }
  test_assert(hw_infrared_init_device(path, NULL, NULL) == NULL);
  for (size_t i = 0; i + 1 < HW_INFRARED_CAPACITY; i++) {
    hw_infrared_deinit(more[i]);
  }
  hw_infrared_deinit(ir);

  // Receiving only, which doesn't send
  ir = hw_infrared_init_device(path, NULL, NULL);
  test_assert(ir != NULL);
  test_assert(hw_infrared_can_receive(ir) && !hw_infrared_can_send(ir));
  test_assert(!hw_infrared_transmit(ir, nec, 1));
  hw_infrared_deinit(ir);
}
#endif

test_main_hw(0) {
  test_assert(hw_infrared_init_device(NULL, NULL, NULL) == NULL);
#if defined(SYSTEM_NAME_LINUX)
  test_device();
#else
  test_assert(hw_infrared_init_device("/dev/lirc0", "/dev/lirc0", NULL) == NULL);
#endif
  test_assert(hw_infrared_init(NULL, NULL, NULL) == NULL);
  hw_infrared_deinit(NULL);
  test_assert(!hw_infrared_can_receive(NULL));
  test_assert(!hw_infrared_can_send(NULL));
  test_assert(!hw_infrared_set_callback(NULL, on_event, NULL));
  test_assert(!hw_infrared_transmit(NULL, NULL, 0));
  if (hw_gpio_count(0) == 0) {
    return;
  }

  hw_gpio_t *rx = hw_gpio_init(0, PIN_RX, hw_gpio_none);
  test_assert(rx != NULL);
  test_assert(hw_infrared_init(rx, rx, NULL) == NULL);

#if defined(SYSTEM_NAME_PICO)
  // The timer pauses while a debugger halts the core, as the test runner's
  // does at the start, but PIO doesn't: so that they agree, it doesn't
  timer_hw->dbgpause = 0;

  // A receiver: its pin pulled up, and a mark, then a timeout
  hw_infrared_config_t config = {.timeout_us = TIMEOUT_US};
  test_assert(!pio_irq_handled());
  hw_infrared_t *ir = hw_infrared_init(rx, NULL, &config);
  test_assert(ir != NULL);
  test_assert(hw_infrared_can_receive(ir) && !hw_infrared_can_send(ir));
  test_assert(hw_gpio_get_mode(rx) == hw_gpio_pullup);
  test_assert(pio_irq_handled());
  test_assert(!hw_infrared_transmit(ir, (const uint32_t[]){100}, 1));

  events_t e = {0};
  test_assert(hw_infrared_set_callback(ir, on_event, &e));
  set_mark(true, MARK_US);
  uint32_t mark = set_mark(false, TIMEOUT_US + 5000);
  test_assert(sys_atomic_get(&e.count) == 2);
  test_assert(e.event[0] == hw_infrared_event_mark && about(e.duration_us[0], mark));
  test_assert(e.event[1] == hw_infrared_event_timeout && e.duration_us[1] == TIMEOUT_US);

  // After a timeout, the next mark has no space before it, and a space
  // between two marks is reported
  sys_atomic_set(&e.count, 0);
  set_mark(true, MARK_US);
  uint32_t mark1 = set_mark(false, SPACE_US);
  uint32_t space = set_mark(true, MARK_US);
  uint32_t mark2 = set_mark(false, TIMEOUT_US + 5000);
  test_assert(sys_atomic_get(&e.count) == 4);
  test_assert(e.event[0] == hw_infrared_event_mark && about(e.duration_us[0], mark1));
  test_assert(e.event[1] == hw_infrared_event_space && about(e.duration_us[1], space));
  test_assert(e.event[2] == hw_infrared_event_mark && about(e.duration_us[2], mark2));
  test_assert(e.event[3] == hw_infrared_event_timeout);

  // No callback, no events
  sys_atomic_set(&e.count, 0);
  test_assert(hw_infrared_set_callback(ir, NULL, NULL));
  set_mark(true, MARK_US);
  set_mark(false, TIMEOUT_US + 5000);
  test_assert(sys_atomic_get(&e.count) == 0);
  hw_infrared_deinit(ir);
  test_assert(!pio_irq_handled()); // the interrupt's free for others again
  rx = hw_gpio_init(0, PIN_RX, hw_gpio_none);
  test_assert(rx != NULL); // released

  // When the interrupt's someone else's alone, it's refused, before either
  // pin's touched
  hw_gpio_t *led = hw_gpio_init(0, PIN_TX, hw_gpio_input);
  test_assert(led != NULL);
  hw_gpio_set_mode(rx, hw_gpio_pulldown);
  for (uint i = 0; i < NUM_PIOS; i++) {
    irq_set_exclusive_handler((uint)pio_get_irq_num(pio_get_instance(i), 1), someone_elses);
  }
  test_assert(hw_infrared_init(rx, led, NULL) == NULL);
  test_assert(hw_gpio_get_mode(rx) == hw_gpio_pulldown && hw_gpio_get_mode(led) == hw_gpio_input);
  for (uint i = 0; i < NUM_PIOS; i++) {
    irq_remove_handler((uint)pio_get_irq_num(pio_get_instance(i), 1), someone_elses);
  }
  hw_gpio_deinit(led);

  // Both sides: transmitting takes as long as its durations, ending on a
  // mark or a space, and leaves the LED's pin low
  hw_gpio_t *tx = hw_gpio_init(0, PIN_TX, hw_gpio_none);
  test_assert(tx != NULL);
  ir = hw_infrared_init(rx, tx, NULL);
  test_assert(ir != NULL);
  test_assert(hw_infrared_can_receive(ir) && hw_infrared_can_send(ir));
  test_assert(!hw_gpio_get(tx));
  test_assert(hw_infrared_transmit(ir, NULL, 0));
  test_assert(!hw_infrared_transmit(ir, NULL, 1));

  const uint32_t nec[] = {9000, 4500, 560, 560, 560, 1690, 560}; // 17.43 ms
  uint64_t us = transmit_us(ir, nec, 7);
  test_assert(us > 17300 && us < 17700);
  test_assert(!hw_gpio_get(tx));
  us = transmit_us(ir, nec, 6); // ending on a space, 16.87 ms
  test_assert(us > 16700 && us < 17100);
  test_assert(!hw_gpio_get(tx));
  us = transmit_us(ir, nec, 7); // and from a mark again
  test_assert(us > 17300 && us < 17700);
  test_assert(!hw_gpio_get(tx));

  // The pool, once it's full: the pin's still the caller's
  hw_infrared_t *more[HW_INFRARED_CAPACITY] = {NULL};
  hw_gpio_t *pins[HW_INFRARED_CAPACITY] = {NULL};
  for (size_t i = 0; i + 1 < HW_INFRARED_CAPACITY; i++) {
    pins[i] = hw_gpio_init(0, (uint8_t)(PIN_TX + 1 + i), hw_gpio_none);
    more[i] = hw_infrared_init(NULL, pins[i], NULL);
    test_assert(more[i] != NULL);
  }
  hw_gpio_t *spare = hw_gpio_init(0, (uint8_t)(PIN_TX + HW_INFRARED_CAPACITY), hw_gpio_none);
  test_assert(spare != NULL);
  test_assert(hw_infrared_init(NULL, spare, NULL) == NULL);
  hw_gpio_deinit(spare);
  for (size_t i = 0; i + 1 < HW_INFRARED_CAPACITY; i++) {
    hw_infrared_deinit(more[i]);
  }
  hw_infrared_deinit(ir);
  tx = hw_gpio_init(0, PIN_TX, hw_gpio_none);
  test_assert(tx != NULL); // released
  rx = hw_gpio_init(0, PIN_RX, hw_gpio_none);
  test_assert(rx != NULL);
  hw_gpio_deinit(tx);
  hw_gpio_deinit(rx);
#else
  // Not pins: the pin's still the caller's
  test_assert(hw_infrared_init(rx, NULL, NULL) == NULL);
  hw_gpio_deinit(rx);
#endif
}

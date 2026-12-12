#include <picofuse/hw.h>
#include <picofuse/sys.h>
#include <test/test.h>
#if defined(SYSTEM_NAME_PICO)
#include <hardware/gpio.h>
#include <hardware/structs/timer.h>
#include <pico/time.h>
#endif

// hw_i2s_init_out(): refused without pins, a rate or a callback, or with the
// clocks' pins apart. On a Pico, with nothing attached to GP9 to GP11 (the
// Pico Audio Pack's pins), read back as it drives them: frames go at about
// the rate asked for, which the callbacks keep up with; the word clock's
// edges come at that rate; and the left sample's sent while it's low, the
// right while it's high. The same with the clocks' pins either way round.
// Elsewhere there's no I2S.

#define PIN_DATA 9
#define PIN_A 10
#define PIN_B 11
#define RATE 44100
#define WATCH_US 20000

static struct {
  volatile uint32_t frames;
  volatile uint32_t first_us;
  volatile uint32_t last_us;
  volatile bool wrong;
} _sent;

// Every frame the left sample all ones, the right all zeros
static void _fill(hw_i2s_t *i2s, uint32_t *frames, size_t count,
                  void *userdata) {
  (void)i2s;
  if (userdata != &_sent) {
    _sent.wrong = true;
  }
  for (size_t i = 0; i < count; i++) {
    frames[i] = 0x0000FFFFu;
  }
#if defined(SYSTEM_NAME_PICO)
  uint32_t now = time_us_32();
  if (_sent.frames == 0) {
    _sent.first_us = now;
  }
  _sent.last_us = now;
#endif
  _sent.frames += (uint32_t)count;
}

#if defined(SYSTEM_NAME_PICO)
static void _test_output(uint8_t bclk_pin, uint8_t lrclk_pin) {
  hw_gpio_t *data = hw_gpio_init(0, PIN_DATA, hw_gpio_none);
  hw_gpio_t *bclk = hw_gpio_init(0, bclk_pin, hw_gpio_none);
  hw_gpio_t *lrclk = hw_gpio_init(0, lrclk_pin, hw_gpio_none);
  test_assert(data != NULL && bclk != NULL && lrclk != NULL);

  _sent.frames = 0;
  hw_i2s_config_t config = {.rate = RATE};
  hw_i2s_t *i2s = hw_i2s_init_out(data, bclk, lrclk, &config, _fill, &_sent);
  test_assert(i2s != NULL);
  uint32_t rate = hw_i2s_rate(i2s);
  test_assert(rate > RATE * 999u / 1000u && rate < RATE * 1001u / 1000u);

  // The callbacks, at that rate: the first's after a partition of silence
  uint64_t until = time_us_64() + 300000;
  while (_sent.frames < 20 * HW_I2S_DEFAULT_FRAMES && time_us_64() < until) {
  }
  test_assert(!_sent.wrong);
  uint32_t frames = _sent.frames - HW_I2S_DEFAULT_FRAMES;
  double measured =
      (double)frames * 1e6 / (double)(_sent.last_us - _sent.first_us);
  sys_printf("bclk=GP%u lrclk=GP%u rate=%u measured=%.0f\n", bclk_pin,
             lrclk_pin, rate, measured);
  test_assert(measured > rate * 0.99 && measured < rate * 1.01);

  // On the wire: the word clock's rising edges, and the data while it's low
  // and high
  uint32_t mask_lr = 1u << lrclk_pin, mask_data = 1u << PIN_DATA;
  uint32_t edges = 0, low = 0, low_high = 0, high = 0, high_high = 0;
  bool was = (gpio_get_all() & mask_lr) != 0;
  uint64_t start = time_us_64();
  while (time_us_64() - start < WATCH_US) {
    uint32_t all = gpio_get_all();
    bool lr = (all & mask_lr) != 0;
    bool bit = (all & mask_data) != 0;
    if (lr && !was) {
      edges++;
    }
    was = lr;
    if (lr) {
      high++;
      high_high += bit;
    } else {
      low++;
      low_high += bit;
    }
  }
  double expected = (double)rate * WATCH_US / 1e6;
  sys_printf("edges=%u expected=%.0f left=%u/%u right=%u/%u\n", edges, expected,
             low_high, low, high_high, high);
  test_assert(edges > expected * 0.98 && edges < expected * 1.02);
  test_assert(low_high > low * 85u / 100u);
  test_assert(high_high < high * 15u / 100u);

  // Stopped, and the pins released
  hw_i2s_deinit(i2s);
  uint32_t stopped = _sent.frames;
  sleep_ms(20);
  test_assert(_sent.frames == stopped);
  data = hw_gpio_init(0, PIN_DATA, hw_gpio_none);
  test_assert(data != NULL);
  hw_gpio_deinit(data);
}
#endif

test_main_hw(0) {
  hw_i2s_config_t config = {.rate = RATE};
  test_assert(hw_i2s_init_out(NULL, NULL, NULL, &config, _fill, NULL) == NULL);
  test_assert(hw_i2s_rate(NULL) == 0);
  hw_i2s_deinit(NULL);
  if (hw_gpio_count(0) <= PIN_B) {
    return;
  }

  hw_gpio_t *data = hw_gpio_init(0, PIN_DATA, hw_gpio_none);
  hw_gpio_t *a = hw_gpio_init(0, PIN_A, hw_gpio_none);
  hw_gpio_t *b = hw_gpio_init(0, PIN_B, hw_gpio_none);
  test_assert(data != NULL && a != NULL && b != NULL);
  test_assert(hw_i2s_init_out(data, a, b, NULL, _fill, NULL) == NULL);
  test_assert(hw_i2s_init_out(data, a, b, &config, NULL, NULL) == NULL);
  test_assert(hw_i2s_init_out(data, a, b, &(hw_i2s_config_t){0}, _fill, NULL) ==
              NULL);
  test_assert(hw_i2s_init_out(data, a, b,
                              &(hw_i2s_config_t){.rate = RATE, .partitions = 1},
                              _fill, NULL) == NULL);
  test_assert(hw_i2s_init_out(
                  data, a, b,
                  &(hw_i2s_config_t){
                      .rate = RATE, .frames = 256, .partitions = 16777217},
                  _fill, NULL) == NULL); // too big: the ring's size overflows
  test_assert(hw_i2s_init_out(a, data, b, &config, _fill, NULL) ==
              NULL); // clocks apart
  test_assert(hw_i2s_init_out(data, a, data, &config, _fill, NULL) ==
              NULL); // data a clock
#if defined(SYSTEM_NAME_PICO)
  hw_gpio_deinit(data);
  hw_gpio_deinit(a);
  hw_gpio_deinit(b);

  // The timer pauses while a debugger halts the core, as the test runner's
  // does at the start, but PIO doesn't: so that they agree, it doesn't
  timer_hw->dbgpause = 0;
  _test_output(PIN_A, PIN_B); // the word clock above the bit clock
  _test_output(PIN_B, PIN_A); // and below

  // The smallest ring: both partitions sent before the interrupt for the
  // first, and the FIFO filled, before the clocks start. It keeps going
  hw_gpio_t *d = hw_gpio_init(0, PIN_DATA, hw_gpio_none);
  hw_gpio_t *bclk = hw_gpio_init(0, PIN_A, hw_gpio_none);
  hw_gpio_t *lrclk = hw_gpio_init(0, PIN_B, hw_gpio_none);
  _sent.frames = 0;
  hw_i2s_t *i2s = hw_i2s_init_out(
      d, bclk, lrclk,
      &(hw_i2s_config_t){.rate = RATE, .frames = 1, .partitions = 2}, _fill,
      &_sent);
  test_assert(i2s != NULL);
  sleep_ms(10);
  uint32_t before = _sent.frames;
  sleep_ms(50);
  uint32_t frames = _sent.frames - before;
  sys_printf("smallest ring: %u frames in 50 ms\n", frames);
  test_assert(frames > RATE / 20 / 2);
  hw_i2s_deinit(i2s);
#else
  test_assert(hw_i2s_init_out(data, a, b, &config, _fill, NULL) == NULL);
  hw_gpio_deinit(data);
  hw_gpio_deinit(a);
  hw_gpio_deinit(b);
#endif
}

#include <picofuse/dev/pimoroni/presto.h>
#include <picofuse/hid.h>
#include <picofuse/hw.h>
#include <picofuse/pix.h>
#include <picofuse/sys.h>
#include <test/pix.h>
#include <test/test.h>
#include <hardware/clocks.h>

// dev_presto_init() on a Pimoroni Presto: corners on grey - red top left,
// blue top right, green bottom left and white bottom right - then eight bars,
// white, red, green, blue, cyan, magenta, yellow and black from the left, then
// the corners upside down, the backlight dimmed and back, and a beep; then at 480x480,
// at 150 MHz, the corners, the bars, and a white square moving across them,
// and at 200 MHz, the bars and the square, with PSRAM checked as each is
// shown, and the square again, drawn by a run loop from core 1. Pico-only, on the pimoroni_presto board.

#define STEP_MS 1500
#define CORNER 40

static int _pattern = 0;
static pix_point_t _square = {0, 200};
#define SQUARE 60

static void _draw(pix_display_t *display, pix_bitmap_t *bitmap, void *userdata) {
  (void)display;
  (void)userdata;
  pix_size_t size = bitmap->size;
  if (_pattern == 0) {
    pix_bitmap_fill_rect(bitmap, (pix_point_t){0}, size, 0x404040FFu);
    pix_size_t corner = {CORNER, CORNER};
    pix_bitmap_fill_rect(bitmap, (pix_point_t){0, 0}, corner, PIX_COLOR_RED);
    pix_bitmap_fill_rect(bitmap, (pix_point_t){size.w - CORNER, 0}, corner, PIX_COLOR_BLUE);
    pix_bitmap_fill_rect(bitmap, (pix_point_t){0, size.h - CORNER}, corner, PIX_COLOR_GREEN);
    pix_bitmap_fill_rect(bitmap, (pix_point_t){size.w - CORNER, size.h - CORNER}, corner,
                         PIX_COLOR_WHITE);
  } else {
    static const pix_color_t bars[] = {PIX_COLOR_WHITE, PIX_COLOR_RED,   PIX_COLOR_GREEN,
                                       PIX_COLOR_BLUE,  0x00FFFFFFu,     0xFF00FFFFu,
                                       0xFFFF00FFu,     PIX_COLOR_BLACK};
    int16_t w = (int16_t)(size.w / 8);
    for (int i = 0; i < 8; i++) {
      pix_bitmap_fill_rect(bitmap, (pix_point_t){(int16_t)(i * w), 0},
                           (pix_size_t){(uint16_t)w, size.h}, bars[i]);
    }
    if (_pattern == 2) {
      pix_bitmap_fill_rect(bitmap, _square, (pix_size_t){SQUARE, SQUARE}, PIX_COLOR_WHITE);
    }
  }
}

static void _wait(uint32_t ms) {
  uint64_t start = sys_timestamp_ms();
  while (sys_timestamp_ms() - start < ms) {
    test_pix_poll();
    sys_sleep_ms(5);
  }
}

static dev_presto_t *_start(dev_presto_size_t size, uint16_t rotation, dev_presto_clock_t clock) {
  dev_presto_config_t config = {.size = size, .rotation = rotation, .clock = clock};
  dev_presto_t *presto = dev_presto_init(&config);
  test_assert(presto != NULL);
  pix_display_t *display = dev_presto_display(presto);
  test_assert(display != NULL);
  pix_size_t px = pix_display_size(display);
  uint16_t want = size == dev_presto_size_480 ? 480 : 240;
  test_assert(px.w == want && px.h == want);
  sys_printf("[dev_presto] %ux%u at %u MHz\n", px.w, px.h,
             (unsigned)(clock_get_hz(clk_sys) / 1000000u));
  pix_display_set_callback(display, _draw, NULL);
  return presto;
}

static void _show(dev_presto_t *presto, int pattern, const char *name) {
  _pattern = pattern;
  pix_display_invalidate_all(dev_presto_display(presto));
  sys_printf("[dev_presto] %s\n", name);
  _wait(STEP_MS);
}

// A PSRAM buffer written and read back, while the display reads PSRAM too
static void _check_psram(void) {
  size_t n = 64u * 1024u;
  volatile uint16_t *buf = sys_mem_arena_alloc(sys_mem_psram(), n * sizeof(uint16_t));
  test_assert(buf != NULL);
  for (size_t i = 0; i < n; i++) {
    buf[i] = (uint16_t)(i * 7u);
  }
  size_t bad = 0;
  for (size_t i = 0; i < n; i++) {
    bad += buf[i] != (uint16_t)(i * 7u);
  }
  test_assert(bad == 0);
  sys_mem_arena_free(sys_mem_psram(), (void *)buf);
}

// The square, moved across the bars
static void _move(dev_presto_t *presto, const char *name) {
  pix_display_t *display = dev_presto_display(presto);
  _pattern = 2;
  sys_printf("[dev_presto] %s\n", name);
  uint64_t start = sys_timestamp_ms();
  while (sys_timestamp_ms() - start < STEP_MS) {
    pix_point_t old = _square;
    _square.x = (int16_t)((sys_timestamp_ms() - start) * 400 / STEP_MS);
    pix_display_invalidate(display, old, (pix_size_t){SQUARE, SQUARE});
    pix_display_invalidate(display, _square, (pix_size_t){SQUARE, SQUARE});
    test_pix_poll();
    sys_sleep_ms(5);
  }
}

// The square moved across the bars by the run loop on every core, while
// worker 0's held, so it's drawn from core 1, without a poll: each draw after
// the first is posted when the panel says its swap has happened. Last, as the
// run loop's shutdown shuts the test's queue down
#define HOLD ((sys_event_t)(uintptr_t)1)
static uint64_t _run_start;
static sys_atomic_t _run_draws, _run_elsewhere;

static void _draw_run(pix_display_t *display, pix_bitmap_t *bitmap, void *userdata) {
  _draw(display, bitmap, userdata);
  sys_atomic_inc(&_run_draws);
  if (sys_thread_core() != 0) {
    sys_atomic_inc(&_run_elsewhere);
  }
  uint64_t elapsed = sys_timestamp_ms() - _run_start;
  if (elapsed >= STEP_MS) {
    sys_runloop_shutdown(0);
    return;
  }
  pix_display_invalidate(display, _square, (pix_size_t){SQUARE, SQUARE});
  _square.x = (int16_t)(elapsed * 400 / STEP_MS);
  pix_display_invalidate(display, _square, (pix_size_t){SQUARE, SQUARE});
}

static void _run_event(sys_event_t event) {
  if (pix_event_owned(test_pix(NULL), event)) {
    pix_draw(test_pix(NULL), event);
  } else if (event == HOLD) {
    sys_sleep_ms(STEP_MS);
  }
}

static void _run(dev_presto_t *presto, const char *name) {
  sys_event_queue_t *queue;
  test_pix(&queue);
  pix_display_t *display = dev_presto_display(presto);
  _pattern = 2;
  _square.x = 0;
  sys_atomic_init(&_run_draws, 0);
  sys_atomic_init(&_run_elsewhere, 0);
  pix_display_set_callback(display, _draw_run, NULL);
  pix_display_invalidate_all(display);
  sys_printf("[dev_presto] %s\n", name);
  _run_start = sys_timestamp_ms();
  test_assert(sys_event_queue_try_push_main(queue, HOLD));
  test_assert(sys_runloop_run(0, queue, NULL, _run_event, NULL, NULL) == 0);
  sys_printf("[dev_presto] %u draws, %u from core 1\n", (unsigned)sys_atomic_get(&_run_draws),
             (unsigned)sys_atomic_get(&_run_elsewhere));
  test_assert(sys_atomic_get(&_run_draws) > 2 && sys_atomic_get(&_run_elsewhere) > 0);
}

// The square where the screen's touched, for TOUCH_MS, with each touch printed
#define TOUCH_MS 6000
static void _touch(dev_presto_t *presto, const char *name) {
  pix_display_t *display = dev_presto_display(presto);
  pix_size_t size = pix_display_size(display);
  sys_event_queue_t *queue = sys_event_queue_init(16);
  test_assert(queue != NULL);
  hid_t *hid = hid_init(queue);
  test_assert(hid != NULL);
  test_assert(dev_presto_register_hid(NULL, hid, NULL) == NULL);
  hid_device_t *device = dev_presto_register_hid(presto, hid, NULL);
  test_assert(device != NULL);
  test_assert(dev_presto_register_hid(presto, hid, NULL) == NULL); // it's registered

  _pattern = 1;
  pix_display_invalidate_all(display);
  sys_printf("[dev_presto] %s: touch the screen\n", name);
  uint64_t start = sys_timestamp_ms();
  while (sys_timestamp_ms() - start < TOUCH_MS) {
    hid_poll(hid);
    test_pix_poll();
    sys_event_t event = sys_event_queue_timed_pop(queue, 5);
    if (event == NULL || !hid_event_owned(hid, event)) {
      continue;
    }
    hid_event_t *e = (hid_event_t *)event;
    if (e->type == hid_event_type_touch) {
      hid_touch_t *t = &e->data.touch;
      test_assert(t->point.x >= 0 && t->point.x < size.w && t->point.y >= 0 && t->point.y < size.h);
      sys_printf("[dev_presto] slot %u %s at %d,%d\n", t->slot,
                 (t->state & hid_state_off) ? "up" : (t->state & hid_state_repeat) ? "moved" : "down",
                 t->point.x, t->point.y);
      if (t->slot == 0) {
        pix_display_invalidate(display, _square, (pix_size_t){SQUARE, SQUARE});
        _pattern = 2;
        _square.x = (int16_t)(t->point.x - SQUARE / 2);
        _square.y = (int16_t)(t->point.y - SQUARE / 2);
        pix_display_invalidate(display, _square, (pix_size_t){SQUARE, SQUARE});
      }
    }
    hid_event_free(e);
  }

  // Deregistered here, and again by dev_presto_deinit(), which is then a no-op
  hid_deregister(hid, device);
  test_assert(dev_presto_register_hid(presto, hid, NULL) != NULL);
  hid_deinit(hid);
  sys_event_queue_deinit(queue);
}

test_main_hw(0) {
  dev_presto_config_t bad[] = {{.rotation = 90}, {.size = 7}, {.clock = 9}};
  for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
    test_assert(dev_presto_init(&bad[i]) == NULL);
  }
  test_assert(dev_presto_display(NULL) == NULL);
  test_assert(dev_presto_backlight(NULL) == NULL);
  test_assert(dev_presto_buzzer(NULL) == NULL);
  dev_presto_deinit(NULL);

  // 240x240, with the defaults: corners, and then bars
  dev_presto_t *presto = dev_presto_init(NULL);
  test_assert(presto != NULL);
  test_assert(dev_presto_init(NULL) == NULL); // it's started
  uint32_t hz = clock_get_hz(clk_sys);
  dev_presto_config_t faster = {.clock = dev_presto_clock_200mhz};
  test_assert(dev_presto_init(&faster) == NULL); // nor at another clock,
  test_assert(clock_get_hz(clk_sys) == hz);      // which is left as it is
  dev_presto_deinit(presto);
  presto = _start(dev_presto_size_240, 0, dev_presto_clock_keep);
  _show(presto, 0, "corners");
  _show(presto, 1, "bars");
  dev_presto_deinit(presto);

  // Upside down, and the backlight dimmed and back
  presto = _start(dev_presto_size_240, 0, dev_presto_clock_keep);
  _touch(presto, "touch, 240");
  dev_presto_deinit(presto);
  presto = _start(dev_presto_size_480, 180, dev_presto_clock_keep);
  _touch(presto, "touch, 480 upside down");
  dev_presto_deinit(presto);
  _square = (pix_point_t){0, 200};

  presto = _start(dev_presto_size_240, 180, dev_presto_clock_keep);
  _show(presto, 0, "corners, upside down");
  hw_led_t *backlight = dev_presto_backlight(presto);
  test_assert(backlight != NULL);
  for (int percent = 100; percent >= 10; percent -= 10) {
    test_assert(hw_led_set_brightness(backlight, 0, (float)percent));
    _wait(100);
  }
  test_assert(hw_led_set_brightness(backlight, 0, 100.0f));
  hw_buzzer_t *buzzer = dev_presto_buzzer(presto);
  test_assert(buzzer != NULL);
  test_assert(hw_buzzer_tone(buzzer, 880, 100));
  _wait(200);
  dev_presto_deinit(presto);

  // 480x480, at 150 MHz and then 200 MHz: corners, bars, and a square moving
  // across them, with PSRAM checked as it's shown
  presto = _start(dev_presto_size_480, 0, dev_presto_clock_150mhz);
  _show(presto, 0, "corners, 480");
  _show(presto, 1, "bars, 480");
  _check_psram();
  _move(presto, "moving square, 480");
  dev_presto_deinit(presto);
  _square.x = 0;
  presto = _start(dev_presto_size_480, 0, dev_presto_clock_200mhz);
  _show(presto, 1, "bars, 480 at 200 MHz");
  _check_psram();
  _move(presto, "moving square, 480 at 200 MHz");
  _run(presto, "moving square, 480, drawn from core 1");
  dev_presto_deinit(presto);
}

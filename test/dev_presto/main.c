#include <picofuse/dev/pimoroni/presto.h>
#include <picofuse/hw.h>
#include <picofuse/pix.h>
#include <picofuse/sys.h>
#include <test/test.h>

// dev_presto_init() on a Pimoroni Presto: corners on grey - red top left,
// blue top right, green bottom left and white bottom right - then eight bars,
// white, red, green, blue, cyan, magenta, yellow and black from the left, then
// the corners upside down, and the backlight dimmed and back. Pico-only, on
// the pimoroni_presto board.

#define STEP_MS 1500
#define CORNER 40

static int _pattern = 0;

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
  }
}

static void _wait(uint32_t ms) {
  uint64_t start = sys_timestamp_ms();
  while (sys_timestamp_ms() - start < ms) {
    pix_poll();
    sys_sleep_ms(5);
  }
}

static dev_presto_t *_start(uint16_t rotation) {
  dev_presto_t *presto = dev_presto_init(rotation);
  test_assert(presto != NULL);
  pix_display_t *display = dev_presto_display(presto);
  test_assert(display != NULL);
  pix_size_t size = pix_display_size(display);
  test_assert(size.w == 240 && size.h == 240);
  pix_display_set_callback(display, _draw, NULL);
  return presto;
}

test_main_hw(0) {
  test_assert(dev_presto_init(90) == NULL);
  test_assert(dev_presto_display(NULL) == NULL);
  test_assert(dev_presto_backlight(NULL) == NULL);
  dev_presto_deinit(NULL);

  // Corners, and then bars
  dev_presto_t *presto = _start(0);
  test_assert(dev_presto_init(0) == NULL); // it's started
  sys_printf("[dev_presto] corners\n");
  _wait(STEP_MS);
  _pattern = 1;
  pix_display_invalidate_all(dev_presto_display(presto));
  sys_printf("[dev_presto] bars\n");
  _wait(STEP_MS);
  dev_presto_deinit(presto);

  // Upside down, and the backlight dimmed and back
  _pattern = 0;
  presto = _start(180);
  sys_printf("[dev_presto] corners, upside down\n");
  _wait(STEP_MS);
  hw_led_t *backlight = dev_presto_backlight(presto);
  test_assert(backlight != NULL);
  for (int percent = 100; percent >= 10; percent -= 10) {
    test_assert(hw_led_set_brightness(backlight, 0, (float)percent));
    _wait(100);
  }
  test_assert(hw_led_set_brightness(backlight, 0, 100.0f));
  _wait(500);
  dev_presto_deinit(presto);
}

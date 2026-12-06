#include <picofuse/dev/sdl.h>
#include <picofuse/pix.h>
#include <picofuse/sys.h>
#include <test/pix.h>
#include <test/test.h>

// dev_sdl_init() in an 800x480 window, where SDL3 is installed, such as with
// Homebrew on a Mac: color bars, and a square moved over them
// for a few seconds, redrawing only where it was and where it is, and none
// while nothing changes. Skips without SDL3, or a display to open a window
// on.

#define RUN_MS 3000
#define SQUARE 48

static const pix_color_t _bars[] = {PIX_COLOR_WHITE, 0xFFFF00FFu, 0x00FFFFFFu, PIX_COLOR_GREEN,
                                    0xFF00FFFFu,     PIX_COLOR_RED, PIX_COLOR_BLUE, PIX_COLOR_BLACK};
#define BARS (sizeof(_bars) / sizeof(_bars[0]))

static int _draws = 0;
static int _read = 0; // colors read back, as RGB565
static int _square = -1; // its x, or -1 before it's drawn
static int _previous = -1;

static void _draw(pix_display_t *display, pix_bitmap_t *bitmap, void *userdata) {
  (void)userdata;
  _draws++;

  // Only the area which changed: the bars under it, which is all of them the
  // first time
  pix_point_t dirty;
  pix_size_t dirty_size;
  test_assert(pix_display_dirty(display, &dirty, &dirty_size));
  int top = dirty.y, bottom = dirty.y + dirty_size.h;
  pix_size_t size = bitmap->size;
  for (size_t i = 0; i < BARS; i++) {
    int left = (int)(size.w * i / BARS), right = (int)(size.w * (i + 1) / BARS);
    left = left > dirty.x ? left : dirty.x;
    right = right < dirty.x + dirty_size.w ? right : dirty.x + dirty_size.w;
    if (right > left) {
      pix_bitmap_fill_rect(bitmap, (pix_point_t){.x = (int16_t)left, .y = (int16_t)top},
                           (pix_size_t){.w = (uint16_t)(right - left), .h = (uint16_t)(bottom - top)},
                           _bars[i]);
    }
  }

  // The square, half way down
  if (_square >= 0) {
    pix_bitmap_fill_rect(bitmap,
                         (pix_point_t){.x = (int16_t)_square, .y = (int16_t)(size.h / 2 - SQUARE / 2)},
                         (pix_size_t){.w = SQUARE, .h = SQUARE}, 0x808080FFu);
  }
}

// Whether a channel the GPU made differs from memory's only at a near-tie: where
// value * max / 255 is within a hair of a half, a GPU's float conversion, which may
// be a little out, can round the other way, by one step
static int _near_tie(uint8_t value, uint8_t got, uint8_t want, unsigned max) {
  if (got == want) {
    return 1;
  }
  unsigned step = max == 31 ? 8 : 4;
  int apart = (int)got - (int)want;
  int twice = (int)(2 * ((value * max) % 255)) - 255; // 0 at exactly a half
  return (apart <= (int)step && apart >= -(int)step) && twice <= 4 && twice >= -4;
}

// A color, filled and read back as RGB565, against the same in memory, which
// both round to: 0 if it differs, but for a near-tie
static int _read_one(pix_bitmap_t *bitmap, pix_color_t color) {
  uint8_t data[2] = {0};
  pix_bitmap_t memory = {
      .data = data, .size = {.w = 1, .h = 1}, .stride = sizeof(data), .fmt = PIX_FMT_RGB565};
  pix_bitmap_set_pixel(&memory, (pix_point_t){0}, color);
  pix_color_t want = pix_bitmap_get_pixel(&memory, (pix_point_t){0});
  pix_bitmap_fill_rect(bitmap, (pix_point_t){0}, (pix_size_t){.w = 1, .h = 1}, color);
  pix_color_t got = pix_bitmap_get_pixel(bitmap, (pix_point_t){0});
  if (got != want && _near_tie(pix_color_r(color), pix_color_r(got), pix_color_r(want), 31) &&
      _near_tie(pix_color_g(color), pix_color_g(got), pix_color_g(want), 63) &&
      _near_tie(pix_color_b(color), pix_color_b(got), pix_color_b(want), 31)) {
    sys_printf("[dev_sdl] RGB565 %08x reads %08x, %08x in memory, at a near-tie\n",
               (unsigned)color, (unsigned)got, (unsigned)want);
    return 1;
  }
  if (got != want) {
    sys_printf("[dev_sdl] RGB565 %08x reads %08x, but %08x in memory\n", (unsigned)color,
               (unsigned)got, (unsigned)want);
    return 0;
  }
  return 1;
}

// Colors, and every level of each channel, filled and read back as RGB565, against
// the same in memory (#142): white's white, and 0xC0 blue's 23 of 31, read back as
// 0xBD
static void _read_back(pix_display_t *display, pix_bitmap_t *bitmap, void *userdata) {
  (void)display;
  (void)userdata;
  static const pix_color_t colors[] = {PIX_COLOR_WHITE, PIX_COLOR_RED, 0x123456FFu, 0x808080FFu};
  int same = 1;
  for (size_t i = 0; i < sizeof(colors) / sizeof(colors[0]); i++) {
    same &= _read_one(bitmap, colors[i]);
  }
  for (unsigned v = 0; v < 256; v++) {
    same &= _read_one(bitmap, PIX_COLOR_RGB((uint8_t)v, (uint8_t)(255 - v), (uint8_t)v));
  }
  same &= _read_one(bitmap, PIX_COLOR_RGB(0, 0, 0xC0));
  test_assert(same);
  test_assert(pix_bitmap_get_pixel(bitmap, (pix_point_t){0}) == PIX_COLOR_RGB(0, 0, 0xBD));
  _read++;
}

test_main_sys(0) {
  // Not a format it can show
  test_assert(dev_sdl_init(NULL, (pix_size_t){.w = 8, .h = 8}, PIX_FMT_MONO, dev_sdl_none) == NULL);

  pix_display_t *display = dev_sdl_init("dev_sdl", (pix_size_t){.w = 800, .h = 480},
                                        PIX_FMT_XRGB8888, dev_sdl_centered);
  if (display == NULL) {
    sys_printf("[dev_sdl] no SDL3, or no display to open a window on, skipping\n");
    return;
  }
  pix_display_set_callback(display, _draw, NULL);

  // The first draw is the whole display
  for (int i = 0; i < 100 && _draws == 0; i++) {
    test_pix_poll();
    sys_sleep_ms(5);
  }
  test_assert(_draws >= 1);
  pix_point_t origin;
  pix_size_t size;

  // The window being shown and exposed redraws it, so it settles first, and then
  // nothing changes, so nothing's drawn
  for (int i = 0; i < 100; i++) {
    test_pix_poll();
    sys_sleep_ms(5);
  }
  int settled = _draws;
  for (int i = 0; i < 50; i++) {
    test_pix_poll();
    sys_sleep_ms(2);
  }
  test_assert(_draws == settled);
  test_assert(!pix_display_dirty(display, &origin, &size));

  // The square, moved as fast as it's drawn, where only where it was and where
  // it is are changed. Its width is the display's, from a draw.
  int width = 0;
  {
    // The display's size, which is the whole area of its first draw
    pix_display_invalidate_all(display);
    pix_display_dirty(display, &origin, &size);
    width = size.w;
  }
  int height = size.h;
  sys_printf("[dev_sdl] %dx%d\n", width, height);
  int frames = _draws;
  uint64_t start = sys_timestamp_ms();
  _square = 0;
  while (sys_timestamp_ms() - start < RUN_MS) {
    if (test_pix_poll()) {
      _previous = _square;
      _square = (_square + 4) % (width - SQUARE);
      int16_t y = (int16_t)(height / 2 - SQUARE / 2);
      pix_display_invalidate(display, (pix_point_t){.x = (int16_t)_previous, .y = y},
                             (pix_size_t){.w = SQUARE, .h = SQUARE});
      pix_display_invalidate(display, (pix_point_t){.x = (int16_t)_square, .y = y},
                             (pix_size_t){.w = SQUARE, .h = SQUARE});
    }
    sys_sleep_ms(1);
  }
  int drawn = _draws - frames;
  uint64_t took = sys_timestamp_ms() - start;
  sys_printf("[dev_sdl] %d redraws in %ums, %.1f a second\n", drawn, (unsigned)took,
             (double)drawn * 1000.0 / (double)took);

  // As fast as it's presented
  test_assert(drawn * 1000 / (int)took >= 20);

  // At most once an interval, when it's set
  pix_display_set_interval(display, 100);
  frames = _draws;
  start = sys_timestamp_ms();
  while (sys_timestamp_ms() - start < 1000) {
    pix_display_invalidate_all(display);
    test_pix_poll();
    sys_sleep_ms(1);
  }
  sys_printf("[dev_sdl] %d redraws in a second at 100ms\n", _draws - frames);
  test_assert(_draws - frames <= 11 && _draws - frames >= 8);

  pix_display_deinit(display);

  // Read back, a pixel decodes as a bitmap of its format in memory does
  display = dev_sdl_init("dev_sdl", (pix_size_t){.w = 4, .h = 4}, PIX_FMT_RGB565, dev_sdl_hidden);
  test_assert(display != NULL);
  pix_display_set_callback(display, _read_back, NULL);
  for (int i = 0; i < 100 && _read == 0; i++) {
    test_pix_poll();
    sys_sleep_ms(5);
  }
  test_assert(_read > 0);
  pix_display_deinit(display);
}

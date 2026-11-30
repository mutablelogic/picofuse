#include <picofuse/dev/sdl.h>
#include <picofuse/pix.h>
#include <picofuse/sys.h>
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

// Each color, filled and read back as RGB565, against the same in memory
static void _read_back(pix_display_t *display, pix_bitmap_t *bitmap, void *userdata) {
  (void)display;
  (void)userdata;
  static const pix_color_t colors[] = {PIX_COLOR_WHITE, PIX_COLOR_RED, 0x123456FFu, 0x808080FFu};
  for (size_t i = 0; i < sizeof(colors) / sizeof(colors[0]); i++) {
    uint8_t data[2] = {0};
    pix_bitmap_t memory = {
        .data = data, .size = {.w = 1, .h = 1}, .stride = sizeof(data), .fmt = PIX_FMT_RGB565};
    pix_bitmap_set_pixel(&memory, (pix_point_t){0}, colors[i]);
    pix_color_t want = pix_bitmap_get_pixel(&memory, (pix_point_t){0});
    pix_bitmap_fill_rect(bitmap, (pix_point_t){0}, (pix_size_t){.w = 1, .h = 1}, colors[i]);
    pix_color_t got = pix_bitmap_get_pixel(bitmap, (pix_point_t){0});
    sys_printf("[dev_sdl] RGB565 %08x reads %08x, as in memory %08x\n", (unsigned)colors[i],
               (unsigned)got, (unsigned)want);
    test_assert(got == want);
    _read++;
  }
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
    pix_poll();
    sys_sleep_ms(5);
  }
  test_assert(_draws >= 1);
  pix_point_t origin;
  pix_size_t size;

  // The window being shown and exposed redraws it, so it settles first, and then
  // nothing changes, so nothing's drawn
  for (int i = 0; i < 100; i++) {
    pix_poll();
    sys_sleep_ms(5);
  }
  int settled = _draws;
  for (int i = 0; i < 50; i++) {
    pix_poll();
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
    if (pix_poll()) {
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
    pix_poll();
    sys_sleep_ms(1);
  }
  sys_printf("[dev_sdl] %d redraws in a second at 100ms\n", _draws - frames);
  test_assert(_draws - frames <= 11 && _draws - frames >= 8);

  pix_display_deinit(display);

  // Read back, a pixel decodes as a bitmap of its format in memory does: RGB565's
  // low bits are zero
  display = dev_sdl_init("dev_sdl", (pix_size_t){.w = 4, .h = 4}, PIX_FMT_RGB565, dev_sdl_hidden);
  test_assert(display != NULL);
  pix_display_set_callback(display, _read_back, NULL);
  for (int i = 0; i < 100 && _read == 0; i++) {
    pix_poll();
    sys_sleep_ms(5);
  }
  test_assert(_read > 0);
  pix_display_deinit(display);
}

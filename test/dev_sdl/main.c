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
static int _read = 0;    // colors read back, as RGB565
static int _blitted = 0; // blits on the GPU checked
static int _scrolls = 0; // blits within the display checked
static int _monos = 0;   // blit_monos on the GPU checked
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

// Blits onto the window on the GPU, each against drawing the same pixels on the
// same window, so both are converted and blended by the GPU: an RGBA32 pattern
// copied at the left, and drawn a pixel at a time at the right, and the same
// with half transparency, blended over blue. And an RGB565 source, which goes
// over in its own format, so it's exactly the source's pixels.
static void _blit_back(pix_display_t *display, pix_bitmap_t *bitmap, void *userdata) {
  (void)display;
  (void)userdata;
  static uint8_t rgba[4][4 * 4], rgb565[4][4 * 2];
  pix_bitmap_t src = {.data = rgba, .size = {.w = 4, .h = 4}, .stride = 16, .fmt = PIX_FMT_RGBA32, .op = PIX_SET};
  pix_bitmap_t src565 = {.data = rgb565, .size = {.w = 4, .h = 4}, .stride = 8, .fmt = PIX_FMT_RGB565, .op = PIX_SET};
  for (int mode = 0; mode < 3; mode++) {
    for (int y = 0; y < 4; y++) {
      for (int x = 0; x < 4; x++) {
        uint8_t alpha = mode == 1 ? 0x80 : 0xFF;
        pix_color_t color = PIX_COLOR_RGBA((uint8_t)(x * 64), (uint8_t)(y * 64), 0xC0, alpha);
        pix_bitmap_set_pixel(&src, (pix_point_t){.x = (int16_t)x, .y = (int16_t)y}, color);
        pix_bitmap_set_pixel(&src565, (pix_point_t){.x = (int16_t)x, .y = (int16_t)y}, color);
      }
    }
    pix_bitmap_set_op(bitmap, PIX_SET);
    pix_bitmap_fill_rect(bitmap, (pix_point_t){0}, (pix_size_t){.w = 8, .h = 8}, PIX_COLOR_BLUE);
    pix_bitmap_set_op(bitmap, mode == 1 ? PIX_BLEND : PIX_SET);

    // The source's columns 1 to 3, at the left: blitted
    pix_bitmap_blit(bitmap, (pix_point_t){.x = 0, .y = 2}, mode == 2 ? &src565 : &src,
                    (pix_point_t){.x = 1, .y = 0}, (pix_size_t){.w = 3, .h = 4});
    for (int y = 0; y < 4; y++) {
      for (int x = 0; x < 3; x++) {
        pix_point_t at = {.x = (int16_t)x, .y = (int16_t)(y + 2)};
        pix_point_t from = {.x = (int16_t)(x + 1), .y = (int16_t)y};
        pix_color_t want;
        if (mode == 2) {
          want = pix_bitmap_get_pixel(&src565, from);
        } else {
          // the same, drawn a pixel at a time at the right
          pix_point_t right = {.x = (int16_t)(x + 4), .y = (int16_t)(y + 2)};
          pix_bitmap_set_pixel(bitmap, right, pix_bitmap_get_pixel(&src, from));
          want = pix_bitmap_get_pixel(bitmap, right);
        }
        if (pix_bitmap_get_pixel(bitmap, at) != want) {
          sys_printf("[dev_sdl] blit %d at %d,%d: %08x, not %08x\n", mode, at.x, at.y,
                     (unsigned)pix_bitmap_get_pixel(bitmap, at), (unsigned)want);
          test_assert(false);
        }
      }
    }
    // Around it, the blue it was
    test_assert(pix_bitmap_get_pixel(bitmap, (pix_point_t){.x = 0, .y = 1}) ==
                pix_bitmap_get_pixel(bitmap, (pix_point_t){.x = 3, .y = 7}));
    _blitted++;
  }
  pix_bitmap_set_op(bitmap, PIX_BLEND);
}

// pix_bitmap_blit_mono() on the GPU matches set_pixel() for each set bit on the
// same window: an opaque color copied, a half-transparent one blended, and one
// copied with its alpha (which SDL leaves to the CPU), from two sources in turn,
// so its cached texture is remade, then used again.
static void _mono_back(pix_display_t *display, pix_bitmap_t *bitmap, void *userdata) {
  (void)display;
  (void)userdata;
  static uint8_t a[4] = {0xF3, 0x6C, 0x1F, 0xA5}, b[4] = {0x3C, 0xC3, 0x7E, 0x81};
  pix_bitmap_t srcs[2] = {
      {.data = a, .size = {.w = 8, .h = 4}, .stride = 1, .fmt = PIX_FMT_MONO, .op = PIX_SET},
      {.data = b, .size = {.w = 8, .h = 4}, .stride = 1, .fmt = PIX_FMT_MONO, .op = PIX_SET}};
  static const struct {
    pix_op_t op;
    pix_color_t color;
  } modes[] = {{PIX_SET, PIX_COLOR_RGBA(0xE0, 0x40, 0x20, 0xFF)},
               {PIX_BLEND, PIX_COLOR_RGBA(0x20, 0xC0, 0x40, 0x80)},
               {PIX_SET, PIX_COLOR_RGBA(0x80, 0x20, 0xC0, 0x40)}};
  for (int n = 0; n < 6; n++) {
    const pix_bitmap_t *src = &srcs[n / 3 % 2 == 0 ? n % 2 : 1 - n % 2];
    int m = n % 3;
    pix_bitmap_set_op(bitmap, PIX_SET);
    pix_bitmap_fill_rect(bitmap, (pix_point_t){0}, bitmap->size, PIX_COLOR_BLUE);
    pix_bitmap_set_op(bitmap, modes[m].op);

    // Its columns 1 to 6 at the left, and the same a pixel at a time at the right
    pix_bitmap_blit_mono(bitmap, (pix_point_t){.x = 0, .y = 2}, src, (pix_point_t){.x = 1, .y = 0},
                         (pix_size_t){.w = 6, .h = 4}, modes[m].color);
    for (int y = 0; y < 4; y++) {
      for (int x = 0; x < 6; x++) {
        pix_point_t from = {.x = (int16_t)(x + 1), .y = (int16_t)y};
        pix_point_t right = {.x = (int16_t)(x + 8), .y = (int16_t)(y + 2)};
        if (pix_bitmap_get_pixel(src, from) == PIX_COLOR_WHITE) {
          pix_bitmap_set_pixel(bitmap, right, modes[m].color);
        }
      }
    }
    for (int y = 0; y < 8; y++) {
      for (int x = 0; x < 8; x++) {
        pix_point_t at = {.x = (int16_t)x, .y = (int16_t)y};
        pix_point_t right = {.x = (int16_t)(x + 8), .y = (int16_t)y};
        if (pix_bitmap_get_pixel(bitmap, at) != pix_bitmap_get_pixel(bitmap, right)) {
          sys_printf("[dev_sdl] blit_mono %d at %d,%d: %08x, not %08x\n", n, x, y,
                     (unsigned)pix_bitmap_get_pixel(bitmap, at),
                     (unsigned)pix_bitmap_get_pixel(bitmap, right));
          test_assert(false);
        }
      }
    }
    _monos++;
  }
  pix_bitmap_set_op(bitmap, PIX_BLEND);
}

// pix_bitmap_blit() within the display itself, on the GPU: a pattern scrolled
// up and left, then down and right, overlapping, as it was before
static void _scroll_back(pix_display_t *display, pix_bitmap_t *bitmap, void *userdata) {
  (void)display;
  (void)userdata;
  pix_color_t before[8][8];
  for (int way = 0; way < 2; way++) {
    pix_bitmap_set_op(bitmap, PIX_SET);
    for (int y = 0; y < 8; y++) {
      for (int x = 0; x < 8; x++) {
        pix_point_t at = {.x = (int16_t)x, .y = (int16_t)y};
        pix_bitmap_set_pixel(bitmap, at, PIX_COLOR_RGB((uint8_t)(x * 32), (uint8_t)(y * 32), 0x80));
        before[y][x] = pix_bitmap_get_pixel(bitmap, at);
      }
    }
    int dx = way ? 2 : 0, dy = way ? 1 : 0, sx = way ? 0 : 2, sy = way ? 0 : 1;
    pix_bitmap_blit(bitmap, (pix_point_t){.x = (int16_t)dx, .y = (int16_t)dy}, bitmap,
                    (pix_point_t){.x = (int16_t)sx, .y = (int16_t)sy}, (pix_size_t){.w = 6, .h = 7});
    for (int y = 0; y < 8; y++) {
      for (int x = 0; x < 8; x++) {
        bool in = x >= dx && x < dx + 6 && y >= dy && y < dy + 7;
        pix_color_t want = in ? before[y - dy + sy][x - dx + sx] : before[y][x];
        pix_color_t got = pix_bitmap_get_pixel(bitmap, (pix_point_t){.x = (int16_t)x, .y = (int16_t)y});
        if (got != want) {
          sys_printf("[dev_sdl] scroll %d at %d,%d: %08x, not %08x\n", way, x, y, (unsigned)got,
                     (unsigned)want);
          test_assert(false);
        }
      }
    }
    _scrolls++;
  }
  pix_bitmap_set_op(bitmap, PIX_BLEND);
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

  // Blits on the GPU, as in memory
  display = dev_sdl_init("dev_sdl", (pix_size_t){.w = 8, .h = 8}, PIX_FMT_RGB565, dev_sdl_hidden);
  test_assert(display != NULL);
  pix_display_set_callback(display, _blit_back, NULL);
  for (int i = 0; i < 100 && _blitted == 0; i++) {
    pix_poll();
    sys_sleep_ms(5);
  }
  sys_printf("[dev_sdl] %d blits on the GPU checked\n", _blitted);
  test_assert(_blitted == 3);
  pix_display_deinit(display);

  // Scrolled within the display, on the GPU
  display = dev_sdl_init("dev_sdl", (pix_size_t){.w = 8, .h = 8}, PIX_FMT_XRGB8888, dev_sdl_hidden);
  test_assert(display != NULL);
  pix_display_set_callback(display, _scroll_back, NULL);
  for (int i = 0; i < 100 && _scrolls == 0; i++) {
    pix_poll();
    sys_sleep_ms(5);
  }
  sys_printf("[dev_sdl] %d scrolls within the display checked\n", _scrolls);
  test_assert(_scrolls == 2);
  pix_display_deinit(display);

  // MONO in a color on the GPU, as set_pixel() draws it
  display = dev_sdl_init("dev_sdl", (pix_size_t){.w = 16, .h = 8}, PIX_FMT_RGBA32, dev_sdl_hidden);
  test_assert(display != NULL);
  pix_display_set_callback(display, _mono_back, NULL);
  for (int i = 0; i < 100 && _monos == 0; i++) {
    pix_poll();
    sys_sleep_ms(5);
  }
  sys_printf("[dev_sdl] %d blit_monos on the GPU checked\n", _monos);
  test_assert(_monos == 6);
  pix_display_deinit(display);
}

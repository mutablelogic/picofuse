#include <picofuse/dev/drm.h>
#include <picofuse/pix.h>
#include <picofuse/sys.h>
#include <test/pix.h>
#include <test/test.h>

// dev_drm_init() on the first DRM device's connected display, such as a
// Raspberry Pi's DSI touch display: color bars, and a square moved over them
// for a few seconds, redrawing only where it was and where it is, at most once
// a refresh, which depends on the display, and none while nothing changes.
// Skips where there's no DRM device or connected display, as on a Mac or in a
// container.

#define RUN_MS 3000
#define SQUARE 48

static const pix_color_t _bars[] = {PIX_COLOR_WHITE, 0xFFFF00FFu, 0x00FFFFFFu, PIX_COLOR_GREEN,
                                    0xFF00FFFFu,     PIX_COLOR_RED, PIX_COLOR_BLUE, PIX_COLOR_BLACK};
#define BARS (sizeof(_bars) / sizeof(_bars[0]))

static int _draws = 0;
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

test_main_sys(0) {
  test_assert(dev_drm_init("/dev/nothing", 0) == NULL);
  test_assert(dev_drm_init(NULL, 45) == NULL);

  pix_display_t *display = dev_drm_init(NULL, 0);
  if (display == NULL) {
    sys_printf("[dev_drm] no DRM device with a connected display, skipping\n");
    return;
  }

  // Turned a quarter, it's as high as it was wide
  pix_size_t screen = pix_display_size(display);
  pix_display_deinit(display);
  display = dev_drm_init(NULL, 90);
  test_assert(display != NULL);
  test_assert(pix_display_size(display).w == screen.h && pix_display_size(display).h == screen.w);
  pix_display_deinit(display);
  display = dev_drm_init(NULL, 0);
  test_assert(display != NULL);
  pix_display_set_callback(display, _draw, NULL);

  // The first draw is the whole display
  for (int i = 0; i < 100 && _draws == 0; i++) {
    test_pix_poll();
    sys_sleep_ms(5);
  }
  test_assert(_draws == 1);
  pix_point_t origin;
  pix_size_t size;
  test_assert(!pix_display_dirty(display, &origin, &size));

  // Nothing changes, so nothing's drawn
  for (int i = 0; i < 50; i++) {
    test_pix_poll();
    sys_sleep_ms(2);
  }
  test_assert(_draws == 1);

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
  sys_printf("[dev_drm] %dx%d\n", width, height);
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
  sys_printf("[dev_drm] %d redraws in %ums, %.1f a second\n", drawn, (unsigned)took,
             (double)drawn * 1000.0 / (double)took);

  // At most once an interval, when it's set
  pix_display_set_interval(display, 100);
  frames = _draws;
  start = sys_timestamp_ms();
  while (sys_timestamp_ms() - start < 1000) {
    pix_display_invalidate_all(display);
    test_pix_poll();
    sys_sleep_ms(1);
  }
  int interval_draws = _draws - frames;
  sys_printf("[dev_drm] %d redraws in a second at 100ms\n", interval_draws);

  // The console comes back, before anything is asserted, so it does even if
  // something fails
  pix_display_deinit(display);

  // It kept up with something like a refresh, whatever the display's is, and the
  // interval held it to about 10 a second
  test_assert(drawn * 1000 / (int)took >= 20);
  test_assert(interval_draws <= 11 && interval_draws >= 8);
}

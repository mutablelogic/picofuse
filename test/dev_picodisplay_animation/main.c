#include <picofuse/dev/pimoroni/picodisplay.h>
#include <picofuse/pix.h>
#include <picofuse/sys.h>
#include <test/pix.h>
#include <test/test.h>

// A Pico Display Pack's whole screen animated at each rotation, 90, 270, 0 and
// 180, for RUN_MS each: diagonal stripes moving left, redrawn as fast as the
// panel takes them, with a red square in the top left corner, and the frames a
// second printed. Synchronised with the panel's tearing signal, the stripes
// don't break. With nothing attached it still runs. PICODISPLAY_INIT is the
// pack's init, from CMake.

#define RUN_MS 3000
#define STRIPE 16
#define STEP 4
#define CORNER 24

static uint32_t _frames = 0;

static void _draw(pix_display_t *display, pix_bitmap_t *bitmap, void *userdata) {
  (void)display;
  (void)userdata;
  int offset = (int)((_frames * STEP) % (2 * STRIPE));
  for (int y = 0; y < bitmap->size.h; y++) {
    // Each row's stripes start where the row above's did, one pixel along
    int start = -((y + offset) % (2 * STRIPE));
    for (int x = start, i = 0; x < bitmap->size.w; x += STRIPE, i++) {
      int x0 = x < 0 ? 0 : x;
      int x1 = x + STRIPE > bitmap->size.w ? bitmap->size.w : x + STRIPE;
      if (x1 > x0) {
        pix_bitmap_fill_rect(bitmap, (pix_point_t){.x = x0, .y = y},
                             (pix_size_t){.w = (uint16_t)(x1 - x0), .h = 1},
                             (i & 1) ? PIX_COLOR_WHITE : PIX_COLOR_BLUE);
      }
    }
  }
  pix_bitmap_fill_rect(bitmap, (pix_point_t){0}, (pix_size_t){.w = CORNER, .h = CORNER},
                       PIX_COLOR_RED);
  _frames++;
}

test_main_hw(0) {
  static const uint16_t rotations[] = {90, 270, 0, 180};
  for (size_t r = 0; r < sizeof(rotations) / sizeof(rotations[0]); r++) {
    dev_picodisplay_t *pack = PICODISPLAY_INIT(rotations[r]);
    test_assert(pack != NULL);
    pix_display_t *display = dev_picodisplay_display(pack);
    test_assert(display != NULL);
    pix_display_set_callback(display, _draw, NULL);

    _frames = 0;
    uint64_t start = sys_timestamp_ms();
    while (sys_timestamp_ms() - start < RUN_MS) {
      pix_display_invalidate_all(display);
      test_pix_poll();
    }
    uint64_t elapsed = sys_timestamp_ms() - start;
    sys_printf("[dev_picodisplay_animation] rotation %u: %u frames in %u ms, %u frames a second\n",
               rotations[r], (unsigned)_frames, (unsigned)elapsed,
               (unsigned)(_frames * 1000u / elapsed));
    test_assert(_frames > 0);
    dev_picodisplay_deinit(pack);
  }
}

#include <picofuse/dev/uc8151.h>
#include <picofuse/hw.h>
#include <picofuse/pix.h>
#include <picofuse/sys.h>
#include <test/pix.h>
#include <test/test.h>

// dev_uc8151_display() on a Pimoroni Pico Inky Pack: a border, a checkerboard
// on the left, stripes on the right and a cross between, refreshed once at the
// default speed. Then at each faster speed, rotated, a block refreshed in full
// and moved with partial refreshes, the last of which stays. With nothing
// attached BUSY's pulled up, so it still runs, and only the refreshes' timing
// differs. Pico-only.

#define CHECK 16

static int _draws = 0;

static void _draw(pix_display_t *display, pix_bitmap_t *bitmap, void *userdata) {
  (void)display;
  (void)userdata;
  _draws++;
  pix_size_t size = bitmap->size;
  int16_t w = (int16_t)size.w, h = (int16_t)size.h, half = (int16_t)(size.w / 2);
  pix_bitmap_fill_rect(bitmap, (pix_point_t){0}, size, PIX_COLOR_WHITE);

  // The checkerboard, and the stripes, four pixels a stripe
  for (int16_t y = 0; y < h; y += CHECK) {
    for (int16_t x = 0; x < half; x += CHECK) {
      if (((x + y) / CHECK) % 2 == 0) {
        pix_bitmap_fill_rect(bitmap, (pix_point_t){.x = x, .y = y},
                             (pix_size_t){.w = CHECK, .h = CHECK}, PIX_COLOR_BLACK);
      }
    }
  }
  for (int16_t y = 0; y < h; y += 8) {
    pix_bitmap_fill_rect(bitmap, (pix_point_t){.x = half, .y = y},
                         (pix_size_t){.w = (uint16_t)(w - half), .h = 4}, PIX_COLOR_BLACK);
  }

  // A white panel in the middle with a cross, and a border round it all
  pix_point_t c = {.x = (int16_t)(half - 40), .y = (int16_t)(h / 2 - 40)};
  pix_bitmap_fill_rect(bitmap, c, (pix_size_t){.w = 80, .h = 80}, PIX_COLOR_WHITE);
  pix_bitmap_draw_line(bitmap, c, (pix_point_t){.x = (int16_t)(c.x + 79), .y = (int16_t)(c.y + 79)},
                       PIX_COLOR_BLACK);
  pix_bitmap_draw_line(bitmap, (pix_point_t){.x = (int16_t)(c.x + 79), .y = c.y},
                       (pix_point_t){.x = c.x, .y = (int16_t)(c.y + 79)}, PIX_COLOR_BLACK);
  pix_bitmap_fill_rect(bitmap, (pix_point_t){0}, (pix_size_t){.w = size.w, .h = 2}, PIX_COLOR_BLACK);
  pix_bitmap_fill_rect(bitmap, (pix_point_t){.y = (int16_t)(h - 2)}, (pix_size_t){.w = size.w, .h = 2},
                       PIX_COLOR_BLACK);
  pix_bitmap_fill_rect(bitmap, (pix_point_t){0}, (pix_size_t){.w = 2, .h = size.h}, PIX_COLOR_BLACK);
  pix_bitmap_fill_rect(bitmap, (pix_point_t){.x = (int16_t)(w - 2)}, (pix_size_t){.w = 2, .h = size.h},
                       PIX_COLOR_BLACK);
}

// A block, which moves a step each redraw, on white
static int _step = 0;

static void _draw_block(pix_display_t *display, pix_bitmap_t *bitmap, void *userdata) {
  (void)display;
  (void)userdata;
  _draws++;
  pix_bitmap_fill_rect(bitmap, (pix_point_t){0}, bitmap->size, PIX_COLOR_WHITE);
  pix_bitmap_fill_rect(bitmap, (pix_point_t){.x = (int16_t)(16 + _step * 48), .y = 44},
                       (pix_size_t){.w = 40, .h = 40}, PIX_COLOR_BLACK);
}

// A redraw, of the whole panel or the strip the block moves along, and its
// refresh waited for, and how long it took, and a poll after it, so it's
// ready again
static uint32_t _refresh(pix_display_t *display, dev_uc8151_t *uc8151, bool all) {
  int draws = _draws;
  uint64_t start = sys_timestamp_ms();
  if (all) {
    pix_display_invalidate_all(display);
  } else {
    pix_display_invalidate(display, (pix_point_t){.y = 44},
                           (pix_size_t){.w = DEV_UC8151_WIDTH, .h = 40});
  }
  while (_draws == draws && sys_timestamp_ms() - start < 1000) {
    test_pix_poll();
  }
  test_assert(_draws == draws + 1);
  while (dev_uc8151_busy(uc8151) && sys_timestamp_ms() - start < 10000) {
    sys_sleep_ms(5);
  }
  uint32_t ms = (uint32_t)(sys_timestamp_ms() - start);
  test_assert(!dev_uc8151_busy(uc8151));
  test_pix_poll();
  return ms;
}

test_main_hw(0) {
  test_assert(dev_uc8151_display(NULL) == NULL);
  test_assert(dev_uc8151_init(NULL, NULL, NULL, NULL, NULL) == NULL);
  test_assert(!dev_uc8151_busy(NULL));

  // The pack's pins: SCK GP18, MOSI GP19, CS GP17, /DC GP20, /RESET GP21 and
  // BUSY GP26, with MISO on GP16, which the pack doesn't use
  hw_gpio_t *sck = hw_gpio_init(0, 18, hw_gpio_spi);
  hw_gpio_t *mosi = hw_gpio_init(0, 19, hw_gpio_spi);
  hw_gpio_t *miso = hw_gpio_init(0, 16, hw_gpio_spi);
  hw_gpio_t *cs = hw_gpio_init(0, 17, hw_gpio_none);
  hw_gpio_t *dc = hw_gpio_init(0, 20, hw_gpio_none);
  hw_gpio_t *rst = hw_gpio_init(0, 21, hw_gpio_none);
  hw_gpio_t *busy = hw_gpio_init(0, 26, hw_gpio_none);
  test_assert(sck != NULL && mosi != NULL && miso != NULL && cs != NULL && dc != NULL &&
              rst != NULL && busy != NULL);
  hw_spi_config_t config = {.cs_active_low = true, .mode = hw_spi_mode_0, .bits_per_word = 8};
  hw_deviceio_t *spi = hw_spi_init(0, sck, mosi, miso, cs, 12000000, &config);
  test_assert(spi != NULL);

  test_assert(dev_uc8151_init(spi, dc, rst, busy, &(dev_uc8151_config_t){.rotation = 90}) ==
              NULL);
  test_assert(dev_uc8151_init(spi, NULL, rst, busy, NULL) == NULL);
  test_assert(dev_uc8151_init(spi, dc, rst, busy, &(dev_uc8151_config_t){.speed = 4}) == NULL);
  uint64_t start = sys_timestamp_ms();
  dev_uc8151_t *uc8151 = dev_uc8151_init(spi, dc, rst, busy, NULL);
  test_assert(uc8151 != NULL);
  sys_printf("[dev_uc8151] started in %ums\n", (unsigned)(sys_timestamp_ms() - start));
  pix_size_t panel;
  dev_uc8151_size(uc8151, &panel);
  test_assert(panel.w == DEV_UC8151_WIDTH && panel.h == DEV_UC8151_HEIGHT);
  pix_display_t *display = dev_uc8151_display(uc8151);
  test_assert(display != NULL);
  pix_display_set_callback(display, _draw, NULL);

  // One redraw, which is the whole panel, and which isn't redrawn until the
  // panel's refreshed. BUSY can go high between its check and the poll's, when
  // the poll redraws it, and that's the second refresh, which is waited for too.
  start = sys_timestamp_ms();
  test_assert(test_pix_poll() && _draws == 1);
  bool refreshing = dev_uc8151_busy(uc8151);
  pix_display_invalidate_all(display);
  bool redrawn = false;
  while (dev_uc8151_busy(uc8151) && sys_timestamp_ms() - start < 10000) {
    if (test_pix_poll()) {
      redrawn = true;
      break;
    }
    sys_sleep_ms(10);
  }
  uint32_t refresh_ms = (uint32_t)(sys_timestamp_ms() - start);
  sys_printf("[dev_uc8151] %ux%u refreshed in %ums%s\n", panel.w, panel.h, (unsigned)refresh_ms,
             refreshing ? "" : ", so there's no Inky Pack attached");
  uint64_t second = sys_timestamp_ms();
  while (redrawn && dev_uc8151_busy(uc8151) && sys_timestamp_ms() - second < 10000) {
    sys_sleep_ms(10);
  }
  test_assert(!dev_uc8151_busy(uc8151) && _draws == (redrawn ? 2 : 1));
  pix_display_deinit(display);
  dev_uc8151_deinit(uc8151);

  // Each faster speed, rotated: a full refresh, and then partial ones as the
  // block moves, which on the panel is from right to left
  static const char *speeds[] = {"default", "medium", "fast", "turbo"};
  for (dev_uc8151_speed_t speed = dev_uc8151_speed_medium; speed <= dev_uc8151_speed_turbo;
       speed++) {
    uc8151 = dev_uc8151_init(spi, dc, rst, busy,
                             &(dev_uc8151_config_t){.rotation = 180, .speed = speed, .partial = 2});
    test_assert(uc8151 != NULL);
    display = dev_uc8151_display(uc8151);
    test_assert(display != NULL);
    pix_display_set_callback(display, _draw_block, NULL);
    _step = 0;
    uint32_t full = _refresh(display, uc8151, true);
    _step = 1;
    uint32_t partial1 = _refresh(display, uc8151, false);
    _step = 2;
    uint32_t partial2 = _refresh(display, uc8151, false);
    sys_printf("[dev_uc8151] %s: full refresh in %ums, partial in %ums and %ums\n", speeds[speed],
               (unsigned)full, (unsigned)partial1, (unsigned)partial2);
    pix_display_deinit(display);
    dev_uc8151_deinit(uc8151);
  }
  hw_deviceio_deinit(spi);
  hw_gpio_deinit(busy);
  hw_gpio_deinit(rst);
  hw_gpio_deinit(dc);
  hw_gpio_deinit(cs);
  hw_gpio_deinit(miso);
  hw_gpio_deinit(mosi);
  hw_gpio_deinit(sck);
}

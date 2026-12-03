#include <picofuse/dev/ssd1677.h>
#include <picofuse/hw.h>
#include <picofuse/pix.h>
#include <picofuse/sys.h>
#include <test/test.h>
#include <unistd.h>

// dev_ssd1677_display() on Waveshare's 7.5inch HD e-Paper HAT on a Raspberry
// Pi: /dev/spidev0.0, /DC GPIO25, /RESET GPIO17, BUSY GPIO24, and on newer
// HATs the panel's power on GPIO18. A border, a solid block in the top left
// corner, a checkerboard on the left, stripes on the right and a cross between,
// refreshed once, which can be looked at, and which stays. Without a panel
// BUSY's pulled down, so it still runs, and only the refresh's timing differs.
// Linux-only.

#define PIN_DC 25
#define PIN_RST 17
#define PIN_BUSY 24
#define PIN_PWR 18
#define CHECK 32

static int _draws = 0;

static void _draw(pix_display_t *display, pix_bitmap_t *bitmap, void *userdata) {
  (void)display;
  (void)userdata;
  _draws++;
  pix_size_t size = bitmap->size;
  int16_t w = (int16_t)size.w, h = (int16_t)size.h, half = (int16_t)(size.w / 2);
  pix_bitmap_fill_rect(bitmap, (pix_point_t){0}, size, PIX_COLOR_WHITE);

  // The checkerboard, and the stripes, eight pixels a stripe
  for (int16_t y = 0; y < h; y += CHECK) {
    for (int16_t x = 0; x < half; x += CHECK) {
      if (((x + y) / CHECK) % 2 == 0) {
        pix_bitmap_fill_rect(bitmap, (pix_point_t){.x = x, .y = y},
                             (pix_size_t){.w = CHECK, .h = CHECK}, PIX_COLOR_BLACK);
      }
    }
  }
  for (int16_t y = 0; y < h; y += 16) {
    pix_bitmap_fill_rect(bitmap, (pix_point_t){.x = half, .y = y},
                         (pix_size_t){.w = (uint16_t)(w - half), .h = 8}, PIX_COLOR_BLACK);
  }

  // A white panel in the middle with a cross, a white block in the top left
  // with a solid one in it, and a border round it all
  pix_point_t c = {.x = (int16_t)(half - 120), .y = (int16_t)(h / 2 - 120)};
  pix_bitmap_fill_rect(bitmap, c, (pix_size_t){.w = 240, .h = 240}, PIX_COLOR_WHITE);
  pix_bitmap_draw_line(bitmap, c, (pix_point_t){.x = (int16_t)(c.x + 239), .y = (int16_t)(c.y + 239)},
                       PIX_COLOR_BLACK);
  pix_bitmap_draw_line(bitmap, (pix_point_t){.x = (int16_t)(c.x + 239), .y = c.y},
                       (pix_point_t){.x = c.x, .y = (int16_t)(c.y + 239)}, PIX_COLOR_BLACK);
  pix_bitmap_fill_rect(bitmap, (pix_point_t){0}, (pix_size_t){.w = 160, .h = 120}, PIX_COLOR_WHITE);
  pix_bitmap_fill_rect(bitmap, (pix_point_t){.x = 24, .y = 24}, (pix_size_t){.w = 112, .h = 72},
                       PIX_COLOR_BLACK);
  for (int16_t i = 0; i < 4; i++) {
    pix_point_t at[] = {{0, 0}, {0, (int16_t)(h - 4)}, {0, 0}, {(int16_t)(w - 4), 0}};
    pix_size_t edge = i < 2 ? (pix_size_t){.w = size.w, .h = 4} : (pix_size_t){.w = 4, .h = size.h};
    pix_bitmap_fill_rect(bitmap, at[i], edge, PIX_COLOR_BLACK);
  }
}

test_main_hw(0) {
  test_assert(dev_ssd1677_display(NULL) == NULL);
  test_assert(dev_ssd1677_init(NULL, NULL, NULL, NULL) == NULL);
  test_assert(!dev_ssd1677_busy(NULL));

  if (access("/dev/spidev0.0", R_OK | W_OK) != 0) {
    sys_printf("[dev_ssd1677] no /dev/spidev0.0, skipping\n");
    return;
  }
  hw_spi_config_t config = {.cs_active_low = true, .mode = hw_spi_mode_0, .bits_per_word = 8};
  hw_deviceio_t *spi = hw_spi_init_device("/dev/spidev0.0", NULL, 10000000, &config);
  hw_gpio_t *dc = hw_gpio_init(0, PIN_DC, hw_gpio_none);
  hw_gpio_t *rst = hw_gpio_init(0, PIN_RST, hw_gpio_none);
  hw_gpio_t *busy = hw_gpio_init(0, PIN_BUSY, hw_gpio_none);
  hw_gpio_t *pwr = hw_gpio_init(0, PIN_PWR, hw_gpio_output);
  test_assert(spi != NULL && dc != NULL && rst != NULL && busy != NULL && pwr != NULL);
  hw_gpio_set(pwr, true);
  sys_sleep_ms(100);

  test_assert(dev_ssd1677_init(spi, NULL, rst, busy) == NULL);
  uint64_t start = sys_timestamp_ms();
  dev_ssd1677_t *ssd1677 = dev_ssd1677_init(spi, dc, rst, busy);
  test_assert(ssd1677 != NULL);
  sys_printf("[dev_ssd1677] started in %ums\n", (unsigned)(sys_timestamp_ms() - start));
  pix_size_t panel;
  dev_ssd1677_size(ssd1677, &panel);
  test_assert(panel.w == DEV_SSD1677_WIDTH && panel.h == DEV_SSD1677_HEIGHT);
  pix_display_t *display = dev_ssd1677_display(ssd1677);
  test_assert(display != NULL);
  pix_display_set_callback(display, _draw, NULL);

  // One redraw, which is the whole panel, and which isn't redrawn until the
  // panel's refreshed. BUSY can fall between its check and the poll's, when
  // the poll redraws it, and that's the second refresh, which is waited for too.
  start = sys_timestamp_ms();
  test_assert(pix_poll() && _draws == 1);
  bool refreshing = dev_ssd1677_busy(ssd1677);
  pix_display_invalidate_all(display);
  bool redrawn = false;
  while (dev_ssd1677_busy(ssd1677) && sys_timestamp_ms() - start < 10000) {
    if (pix_poll()) {
      redrawn = true;
      break;
    }
    sys_sleep_ms(10);
  }
  uint32_t refresh_ms = (uint32_t)(sys_timestamp_ms() - start);
  sys_printf("[dev_ssd1677] %ux%u refreshed in %ums%s\n", panel.w, panel.h, (unsigned)refresh_ms,
             refreshing ? "" : ", so there's no panel attached");
  uint64_t second = sys_timestamp_ms();
  while (redrawn && dev_ssd1677_busy(ssd1677) && sys_timestamp_ms() - second < 10000) {
    sys_sleep_ms(10);
  }
  test_assert(!dev_ssd1677_busy(ssd1677) && _draws == (redrawn ? 2 : 1));

  pix_display_deinit(display);
  dev_ssd1677_deinit(ssd1677);
  hw_gpio_deinit(pwr);
  hw_gpio_deinit(busy);
  hw_gpio_deinit(rst);
  hw_gpio_deinit(dc);
  hw_deviceio_deinit(spi);
}

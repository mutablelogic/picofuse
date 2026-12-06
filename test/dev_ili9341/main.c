#include <picofuse/dev/ili9341.h>
#include <picofuse/hw.h>
#include <picofuse/pix.h>
#include <picofuse/sys.h>
#include <test/pix.h>
#include <test/test.h>
#if defined(SYSTEM_NAME_PICO)
#include <hardware/regs/spi.h>
#include <hardware/spi.h>
#else
#include <unistd.h>
#endif

// dev_ili9341_display(): color bars, and a square moved over them, redrawing
// only where it was and where it is, sent to the panel in the background, when
// the display isn't ready until it's sent. On a Raspberry Pi, the PiTFT on
// /dev/spidev0.0, with /DC on GPIO25, which can be watched. On a Pico, nothing
// has to be attached: the SPI block's own loopback takes what's sent. Skips
// elsewhere.

#define RUN_MS 2000
#define SQUARE 40

static const pix_color_t _bars[] = {PIX_COLOR_WHITE, 0xFFFF00FFu, 0x00FFFFFFu, PIX_COLOR_GREEN,
                                    0xFF00FFFFu,     PIX_COLOR_RED, PIX_COLOR_BLUE, PIX_COLOR_BLACK};
#define BARS (sizeof(_bars) / sizeof(_bars[0]))

static int _draws = 0;
static int _square = -1;

static void _draw(pix_display_t *display, pix_bitmap_t *bitmap, void *userdata) {
  (void)userdata;
  _draws++;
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
  if (_square >= 0) {
    pix_bitmap_fill_rect(bitmap,
                         (pix_point_t){.x = (int16_t)_square, .y = (int16_t)(size.h / 2 - SQUARE / 2)},
                         (pix_size_t){.w = SQUARE, .h = SQUARE}, 0x808080FFu);
  }
}

test_main_hw(0) {
  test_assert(dev_ili9341_display(NULL) == NULL);

  // The panel's SPI device, and its /DC pin
  hw_spi_config_t config = {.cs_active_low = true, .mode = hw_spi_mode_3, .bits_per_word = 8};
#if defined(SYSTEM_NAME_PICO)
  hw_deviceio_t *spi = hw_spi_init_default(31250000, &config);
  test_assert(spi != NULL);
  spi_hw_t *hw = spi_get_hw(spi_default);
  hw->cr1 &= ~SPI_SSPCR1_SSE_BITS;
  hw->cr1 |= SPI_SSPCR1_LBM_BITS;
  hw->cr1 |= SPI_SSPCR1_SSE_BITS;
  hw_gpio_t *dc = hw_gpio_init(0, 20, hw_gpio_none);
  const char *where = "the SPI block's loopback";
#else
  if (access("/dev/spidev0.0", R_OK | W_OK) != 0) {
    sys_printf("[dev_ili9341] no /dev/spidev0.0, skipping\n");
    return;
  }
  hw_deviceio_t *spi = hw_spi_init_device("/dev/spidev0.0", NULL, 32000000, &config);
  hw_gpio_t *dc = hw_gpio_init(0, 25, hw_gpio_none);
  if (spi == NULL || dc == NULL) {
    sys_printf("[dev_ili9341] can't open the PiTFT's SPI device or /DC pin, skipping\n");
    if (spi != NULL) {
      hw_deviceio_deinit(spi);
    }
    if (dc != NULL) {
      hw_gpio_deinit(dc);
    }
    return;
  }
  const char *where = "a PiTFT, if it's attached";
#endif
  test_assert(dc != NULL);
  dev_ili9341_config_t ili_config = {.rotation = 90};
  dev_ili9341_t *ili9341 = dev_ili9341_init(spi, dc, NULL, &ili_config);
  test_assert(ili9341 != NULL);
  pix_display_t *display = dev_ili9341_display(ili9341);
  test_assert(display != NULL);
  pix_display_set_callback(display, _draw, NULL);

  // The first draw is the whole panel, and a pixel changed straight away is
  // drawn once it's sent. Whether a poll comes while it's sending depends on
  // timing, so isn't tested here.
  pix_point_t origin;
  pix_size_t size;
  test_assert(pix_display_dirty(display, &origin, &size));
  sys_printf("[dev_ili9341] %ux%u on %s\n", size.w, size.h, where);
  uint64_t start = sys_timestamp_ms();
  test_assert(test_pix_poll() && _draws == 1);
  pix_display_invalidate(display, (pix_point_t){0}, (pix_size_t){.w = 1, .h = 1});
  while (_draws < 2 && sys_timestamp_ms() - start < 2000) {
    test_pix_poll();
    sys_sleep_ms(1);
  }
  sys_printf("[dev_ili9341] the whole panel in %ums\n", (unsigned)(sys_timestamp_ms() - start));
  test_assert(_draws == 2);

  // Nothing changes, so nothing's drawn
  int settled = _draws;
  for (int i = 0; i < 50; i++) {
    test_pix_poll();
    sys_sleep_ms(2);
  }
  int still = _draws - settled;

  // The square, moved as fast as it's sent
  int frames = _draws, busy = 0, polls = 0;
  int width = size.w, height = size.h;
  start = sys_timestamp_ms();
  _square = 0;
  pix_display_invalidate(display, (pix_point_t){.x = 0, .y = (int16_t)(height / 2 - SQUARE / 2)},
                         (pix_size_t){.w = SQUARE, .h = SQUARE});
  while (sys_timestamp_ms() - start < RUN_MS) {
    polls++;
    if (test_pix_poll()) {
      int previous = _square;
      _square = (_square + 4) % (width - SQUARE);
      int16_t y = (int16_t)(height / 2 - SQUARE / 2);
      pix_display_invalidate(display, (pix_point_t){.x = (int16_t)previous, .y = y},
                             (pix_size_t){.w = SQUARE, .h = SQUARE});
      pix_display_invalidate(display, (pix_point_t){.x = (int16_t)_square, .y = y},
                             (pix_size_t){.w = SQUARE, .h = SQUARE});
    } else {
      busy++;
    }
  }
  int drawn = _draws - frames;
  sys_printf("[dev_ili9341] %d redraws in %ums, %d of %d polls while sending\n", drawn, RUN_MS,
             busy, polls);

  pix_display_deinit(display);
  dev_ili9341_deinit(ili9341);
  hw_gpio_deinit(dc);
  hw_deviceio_deinit(spi);

  test_assert(still == 0);
  test_assert(drawn >= 20);
}

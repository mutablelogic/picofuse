#include <picofuse/dev/st7789.h>
#include <picofuse/hw.h>
#include <picofuse/pix.h>
#include <picofuse/sys.h>
#include <test/pix.h>
#include <test/test.h>

// dev_st7789_display() on a Pimoroni Pico Display Pack: color bars, and a
// square moved over them, redrawing only where it was and where it is, sent in
// the background, which can be watched. The pack's panel is 135x240, shown in
// landscape. With nothing attached it still runs, and only the timing is
// tested. Pico-only.

#define RUN_MS 2000
#define SQUARE 30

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
  test_assert(dev_st7789_display(NULL) == NULL);
  dev_st7789_config_t bad = {.width = 241, .height = 320, .rotation = 0};
  test_assert(dev_st7789_init(NULL, NULL, NULL, NULL, &bad) == NULL);

  // The pack's pins: SCK GP18, MOSI GP19, CS GP17, /DC GP16 and the backlight
  // GP20, with MISO on GP4, which the pack doesn't use
  hw_gpio_t *sck = hw_gpio_init(0, 18, hw_gpio_spi);
  hw_gpio_t *mosi = hw_gpio_init(0, 19, hw_gpio_spi);
  hw_gpio_t *miso = hw_gpio_init(0, 4, hw_gpio_spi);
  hw_gpio_t *cs = hw_gpio_init(0, 17, hw_gpio_none);
  hw_gpio_t *dc = hw_gpio_init(0, 16, hw_gpio_none);
  hw_gpio_t *backlight = hw_gpio_init(0, 20, hw_gpio_output);
  test_assert(sck != NULL && mosi != NULL && miso != NULL && cs != NULL && dc != NULL &&
              backlight != NULL);
  hw_spi_config_t config = {.cs_active_low = true, .mode = hw_spi_mode_0, .bits_per_word = 8};
  hw_deviceio_t *spi = hw_spi_init(0, sck, mosi, miso, NULL, 62500000, &config);
  test_assert(spi != NULL);
  hw_gpio_set(backlight, true);
  const char *where = "a Pico Display Pack, if it's attached";

  dev_st7789_config_t st_config = {.width = 135, .height = 240, .rotation = 90};
  test_assert(dev_st7789_init(spi, cs, dc, NULL, &(dev_st7789_config_t){.width = 135, .height = 240, .rotation = 45}) == NULL);
  test_assert(dev_st7789_init(spi, NULL, dc, NULL, &st_config) == NULL); // its chip select's needed
  test_assert(dev_st7789_init(spi, cs, dc, NULL,
                              &(dev_st7789_config_t){.width = 240, .height = 240}) == NULL);
  dev_st7789_t *st7789 = dev_st7789_init(spi, cs, dc, NULL, &st_config);
  test_assert(st7789 != NULL);
  pix_size_t panel;
  dev_st7789_size(st7789, &panel);
  test_assert(panel.w == 240 && panel.h == 135);
  pix_display_t *display = dev_st7789_display(st7789);
  test_assert(display != NULL);
  pix_display_set_callback(display, _draw, NULL);

  // The first draw is the whole panel, and a pixel changed straight away is
  // drawn once it's sent. Whether a poll comes while it's sending depends on
  // timing, so isn't tested here.
  pix_point_t origin;
  pix_size_t size;
  test_assert(pix_display_dirty(display, &origin, &size));
  sys_printf("[dev_st7789] %ux%u on %s\n", size.w, size.h, where);
  uint64_t start = sys_timestamp_ms();
  test_assert(test_pix_poll() && _draws == 1);
  pix_display_invalidate(display, (pix_point_t){0}, (pix_size_t){.w = 1, .h = 1});
  while (_draws < 2 && sys_timestamp_ms() - start < 2000) {
    test_pix_poll();
    sys_sleep_ms(1);
  }
  sys_printf("[dev_st7789] the whole panel in %ums\n", (unsigned)(sys_timestamp_ms() - start));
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
  sys_printf("[dev_st7789] %d redraws in %ums, %d of %d polls while sending\n", drawn, RUN_MS,
             busy, polls);

  pix_display_deinit(display);
  dev_st7789_deinit(st7789);
  hw_gpio_set(backlight, false);
  hw_deviceio_deinit(spi);
  hw_gpio_deinit(backlight);
  hw_gpio_deinit(dc);
  hw_gpio_deinit(cs);
  hw_gpio_deinit(miso);
  hw_gpio_deinit(mosi);
  hw_gpio_deinit(sck);

  test_assert(still == 0);
  test_assert(drawn >= 20);
}

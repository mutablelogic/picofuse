#include <picofuse/dev/it8951.h>
#include <picofuse/hw.h>
#include <picofuse/pix.h>
#include <picofuse/sys.h>
#include <test/pix.h>
#include <test/test.h>
#include <unistd.h>

// dev_it8951_display() on Waveshare's 9.7inch e-Paper HAT on a Raspberry Pi,
// with its switch on SPI: /dev/spidev0.0, /RESET GPIO17 and HRDY GPIO24, and
// the panel's VCOM, -1.71V, from its cable. A border, a black block in the top
// left corner, a fan of lines a pixel wide, which are only straight with each
// pixel in its place, and sixteen grays, with a full refresh, and then a block
// moved along the bottom with partial refreshes, in grays, or in black and
// white with TEST_IT8951_FAST (PICO_DISPLAY=waveshare970-mono), which can be
// looked at, and which stays. Skips without a
// controller. Linux-only.

#define PIN_RST 17
#define PIN_HRDY 24
#define VCOM 1710
#ifndef TEST_IT8951_FAST
#define TEST_IT8951_FAST 0
#endif

#define MOVES 6 // the block's steps, across the panel

static int _draws = 0;
static int _step = 0;

static void _draw(pix_display_t *display, pix_bitmap_t *bitmap, void *userdata) {
  (void)display;
  (void)userdata;
  _draws++;
  pix_size_t size = bitmap->size;
  int16_t w = (int16_t)size.w, h = (int16_t)size.h;
  pix_bitmap_fill_rect(bitmap, (pix_point_t){0}, size, PIX_COLOR_WHITE);
  for (int16_t i = 0; i < 4; i++) {
    pix_point_t at[] = {{0, 0}, {0, (int16_t)(h - 8)}, {0, 0}, {(int16_t)(w - 8), 0}};
    pix_size_t edge = i < 2 ? (pix_size_t){.w = size.w, .h = 8} : (pix_size_t){.w = 8, .h = size.h};
    pix_bitmap_fill_rect(bitmap, at[i], edge, PIX_COLOR_BLACK);
  }
  pix_bitmap_fill_rect(bitmap, (pix_point_t){.x = 40, .y = 40}, (pix_size_t){.w = 320, .h = 200},
                       PIX_COLOR_BLACK);

  // Lines a pixel wide, at angles, to the block's right, which are only
  // straight if each pixel's in its place
  for (int16_t i = 0; i <= 8; i++) {
    pix_bitmap_draw_line(bitmap, (pix_point_t){.x = 400, .y = 240},
                         (pix_point_t){.x = (int16_t)(400 + i * 50), .y = 40}, PIX_COLOR_BLACK);
  }

  // Sixteen grays, from black to white
  uint16_t step = (uint16_t)((w - 80) / 16);
  for (int i = 0; i < 16; i++) {
    uint8_t v = (uint8_t)(i * 17);
    pix_bitmap_fill_rect(bitmap, (pix_point_t){.x = (int16_t)(40 + i * step), .y = 300},
                         (pix_size_t){.w = step, .h = 240}, PIX_COLOR_RGB(v, v, v));
  }

  // The block which moves, a step each redraw
  pix_bitmap_fill_rect(bitmap, (pix_point_t){.x = (int16_t)(40 + _step * 160), .y = (int16_t)(h - 200)},
                       (pix_size_t){.w = 120, .h = 120}, PIX_COLOR_BLACK);
}

// A redraw, of the whole panel or the strip the block moves along, and its
// refresh waited for, and how long it took, and a poll after it, so it's
// ready again
static uint32_t _refresh(pix_display_t *display, dev_it8951_t *it8951, bool all) {
  int draws = _draws;
  uint64_t start = sys_timestamp_ms();
  if (all) {
    pix_display_invalidate_all(display);
  } else {
    pix_size_t size;
    dev_it8951_size(it8951, &size);
    pix_display_invalidate(display, (pix_point_t){.y = (int16_t)(size.h - 200)},
                           (pix_size_t){.w = size.w, .h = 120});
  }
  while (_draws == draws && sys_timestamp_ms() - start < 10000) {
    test_pix_poll();
  }
  test_assert(_draws == draws + 1);
  while (dev_it8951_busy(it8951) && sys_timestamp_ms() - start < 10000) {
    sys_sleep_ms(5);
  }
  uint32_t ms = (uint32_t)(sys_timestamp_ms() - start);
  test_assert(!dev_it8951_busy(it8951));
  test_pix_poll();
  return ms;
}

test_main_hw(0) {
  test_assert(dev_it8951_display(NULL) == NULL);
  test_assert(dev_it8951_init(NULL, NULL, NULL, NULL) == NULL);
  test_assert(!dev_it8951_busy(NULL));
  test_assert(dev_it8951_vcom(NULL) == 0);

  if (access("/dev/spidev0.0", R_OK | W_OK) != 0) {
    sys_printf("[dev_it8951] no /dev/spidev0.0, skipping\n");
    return;
  }
  hw_spi_config_t config = {.cs_active_low = true, .mode = hw_spi_mode_0, .bits_per_word = 8};
  hw_deviceio_t *spi = hw_spi_init_device("/dev/spidev0.0", NULL, 12000000, &config);
  hw_gpio_t *rst = hw_gpio_init(0, PIN_RST, hw_gpio_none);
  hw_gpio_t *hrdy = hw_gpio_init(0, PIN_HRDY, hw_gpio_none);
  test_assert(spi != NULL && rst != NULL && hrdy != NULL);
  test_assert(dev_it8951_init(spi, rst, NULL, NULL) == NULL);
  test_assert(dev_it8951_init(spi, rst, hrdy, &(dev_it8951_config_t){.rotation = 90}) == NULL);

  {
    bool fast = TEST_IT8951_FAST;
    uint64_t start = sys_timestamp_ms();
    dev_it8951_config_t it_config = {.vcom = VCOM, .partial = MOVES, .fast = fast};
    dev_it8951_t *it8951 = dev_it8951_init(spi, rst, hrdy, &it_config);
    if (it8951 == NULL) {
      sys_printf("[dev_it8951] no IT8951 attached, skipping\n");
      hw_gpio_deinit(hrdy);
      hw_gpio_deinit(rst);
      hw_deviceio_deinit(spi);
      return;
    }
    pix_size_t panel;
    dev_it8951_size(it8951, &panel);
    sys_printf("[dev_it8951] %ux%u, VCOM -%umV, started in %ums\n", panel.w, panel.h,
               dev_it8951_vcom(it8951), (unsigned)(sys_timestamp_ms() - start));
    test_assert(dev_it8951_vcom(it8951) == VCOM);
    pix_display_t *display = dev_it8951_display(it8951);
    test_assert(display != NULL);
    pix_display_set_callback(display, _draw, NULL);

    _step = 0;
    uint32_t full = _refresh(display, it8951, true);
    uint32_t partial[MOVES];
    for (int i = 0; i < MOVES; i++) {
      _step = i + 1;
      partial[i] = _refresh(display, it8951, false);
    }
    uint32_t slowest = 0;
    for (int i = 0; i < MOVES; i++) {
      slowest = partial[i] > slowest ? partial[i] : slowest;
    }
    sys_printf("[dev_it8951] full refresh in %ums, %d partial (%s) in up to %ums\n",
               (unsigned)full, MOVES, fast ? "black and white" : "grays", (unsigned)slowest);
    pix_display_deinit(display);
    dev_it8951_deinit(it8951);
  }

  hw_gpio_deinit(hrdy);
  hw_gpio_deinit(rst);
  hw_deviceio_deinit(spi);
}

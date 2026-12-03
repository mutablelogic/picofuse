/**
 * @file st7789.h
 * @brief ST7789 TFT display controller driver (SPI).
 * @defgroup ST7789 ST7789
 * @ingroup Display
 *
 * Driver for ST7789-based TFT panels over a 4-wire serial interface: `/CS`,
 * which the driver drives, `SCL`, `SDA` and `/DC` (data/command), with an
 * optional `/RESET`. It's the same command set as the ILI9341. A panel
 * smaller than the controller's 240x320 memory sits at an offset within it,
 * which differs from one panel to another, so the panels it knows are 240x320,
 * which fills it, as on Pimoroni's Pico Display Pack 2.8", and the 1.14"
 * Pico Display Pack's 135x240. Others, such as 240x240 panels, are refused.
 * Pixels are RGB565.
 *
 * The panel refreshes from its memory as it's written, so a picture which
 * changes can tear: with its tearing signal (`te_pin`), on a Pico, the
 * display waits for a refresh to start, and sends the pixels in the order the
 * panel refreshes, faster than it does, so it doesn't.
 *
 * The backlight isn't the controller's, so it's the caller's: on a Pico
 * Display Pack it's GP20, which hw_led_init_pwm() can dim.
 *
 * @code
 * // Pimoroni Pico Display Pack, landscape: SCK GP18, MOSI GP19, CS GP17, which
 * // the driver drives, and /DC GP16, so not the SPI default's pins, whose MISO
 * // is GP16 - GP4 is free
 * hw_gpio_t *sck = hw_gpio_init(0, 18, hw_gpio_spi);
 * hw_gpio_t *mosi = hw_gpio_init(0, 19, hw_gpio_spi);
 * hw_gpio_t *miso = hw_gpio_init(0, 4, hw_gpio_spi);
 * hw_deviceio_t *spi = hw_spi_init(0, sck, mosi, miso, NULL, 62500000, NULL);
 * hw_gpio_t *cs = hw_gpio_init(0, 17, hw_gpio_none);
 * hw_gpio_t *dc = hw_gpio_init(0, 16, hw_gpio_none);
 * dev_st7789_config_t config = {.width = 135, .height = 240, .rotation = 90};
 * dev_st7789_t *st7789 = dev_st7789_init(spi, cs, dc, NULL, &config);
 * pix_display_t *display = dev_st7789_display(st7789);
 * @endcode
 */
#pragma once

#include <picofuse/hw.h>
#include <picofuse/pix.h>
#include <stdbool.h>
#include <stdint.h>

///////////////////////////////////////////////////////////////////////////////
// TYPES

/**
 * @brief Opaque ST7789 handle.
 * @ingroup ST7789
 */
typedef struct dev_st7789_t dev_st7789_t;

/**
 * @brief ST7789 options.
 * @ingroup ST7789
 */
typedef struct {
  uint16_t width;    ///< The panel's width in portrait: 135 for a Pico
                     ///< Display Pack, or 240
  uint16_t height;   ///< The panel's height in portrait: 240 for a Pico
                     ///< Display Pack, or 320
  uint16_t rotation; ///< Degrees clockwise from portrait - 0, 90, 180 or 270.
                     ///< 90 and 270 swap the width and height.
  hw_gpio_t *te_pin; ///< The panel's tearing signal, `TE`, or `NULL`: an
                     ///< input, whose callback the driver sets until it's
                     ///< deinitialized (see hw_gpio_set_callback()). With
                     ///< it, on a Pico, the display sends its pixels from the
                     ///< start of a refresh, in the order the panel refreshes,
                     ///< so it doesn't tear, at most once a refresh: 60 Hz, or
                     ///< 39 Hz for a 240x320 panel, which is slower than a
                     ///< screen can be sent.
} dev_st7789_config_t;

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

/** @name Lifecycle
 * @{ */

/**
 * @brief Initialize an ST7789 display over SPI.
 * @ingroup ST7789
 * @param device SPI device handle, at mode 0 or 3, opened without a chip
 * select of its own.
 * @param cs_pin GPIO handle for `/CS`, which the driver holds low through a
 * command and its arguments, and through the pixels after memory write, as the
 * ST7789 needs. Required: a device's own chip select, which pulses for each
 * transfer, splits them.
 * @param dc_pin GPIO handle for `/DC`. Required.
 * @param rst_pin GPIO handle for `/RESET`, or `NULL` to reset it with its
 * software reset command, as on a Pico Display Pack.
 * @param config Its size and rotation. Required.
 * @return ST7789 handle, or `NULL` on failure, including a size other than
 * 135x240 or 240x320, or a rotation other than 0, 90, 180 or 270.
 */
dev_st7789_t *dev_st7789_init(hw_deviceio_t *device, hw_gpio_t *cs_pin, hw_gpio_t *dc_pin,
                              hw_gpio_t *rst_pin, const dev_st7789_config_t *config);

/**
 * @brief Deinitialize an ST7789 handle. Passing `NULL` is a no-op.
 * @ingroup ST7789
 */
void dev_st7789_deinit(dev_st7789_t *st7789);

/** @} */

///////////////////////////////////////////////////////////////////////////////
// METHODS

/** @name Methods
 * @{ */

/**
 * @brief Get the display's size at its rotation.
 * @ingroup ST7789
 * @param st7789 ST7789 handle.
 * @param out_size Set to the size, or left as it is if @p st7789 is invalid.
 */
void dev_st7789_size(const dev_st7789_t *st7789, pix_size_t *out_size);

/**
 * @brief Write a rectangle of RGB565 pixels, which are big-endian already.
 * @ingroup ST7789
 * @return `false` if the bitmap isn't @ref PIX_FMT_RGB565, or is outside the
 * display.
 */
bool dev_st7789_write(dev_st7789_t *st7789, pix_point_t origin, const pix_bitmap_t *bitmap);

/**
 * @brief Return a pix display for an ST7789.
 * @ingroup ST7789
 * @param st7789 ST7789 handle, which has to outlive the display, and isn't
 * deinitialized with it.
 * @return A display of the panel's size at its rotation, @ref PIX_FMT_RGB565,
 * or `NULL`.
 *
 * As dev_ili9341_display(): drawn into a bitmap in ordinary memory, in the
 * CPU's byte order, with the area which changed sent to the panel, in the
 * background where its device can.
 */
pix_display_t *dev_st7789_display(dev_st7789_t *st7789);

/** @} */

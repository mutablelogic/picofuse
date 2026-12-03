/**
 * @file ssd1677.h
 * @brief SSD1677 e-paper display controller driver (SPI).
 * @defgroup SSD1677 SSD1677
 * @ingroup Display
 *
 * Driver for black and white e-paper panels of up to 960x680 with an SSD1677
 * controller, such as Waveshare's 7.5inch HD e-Paper HAT (880x528), over SPI: `SCL`,
 * `SDA` and `/CS`, which are the SPI device's, `/DC` (data/command),
 * `/RESET`, and `BUSY`, which is high while the panel is busy. The panel keeps
 * its picture without power. A full refresh, which flashes, takes about three
 * and a half seconds on Waveshare's panel, and a partial one, which changes
 * only the pixels which have changed, under a second, with the controller's
 * own waveforms. Partial refreshes leave a little of what was there, so a full
 * one clears it every so often.
 *
 * Its start-up follows Waveshare's driver (waveshareteam/e-Paper,
 * EPD_7in5_HD.c), and its window Solomon Systech's datasheet.
 *
 * @code
 * // Waveshare's HAT on a Raspberry Pi: SPI0 with CE0, /DC GPIO25, /RESET
 * // GPIO17 and BUSY GPIO24, and on newer HATs, the panel's power on GPIO18
 * hw_deviceio_t *spi = hw_spi_init_device("/dev/spidev0.0", NULL, 10000000, &config);
 * dev_ssd1677_t *ssd1677 = dev_ssd1677_init(spi, dc, rst, busy, NULL);
 * pix_display_t *display = dev_ssd1677_display(ssd1677);
 * @endcode
 */
#pragma once

#include <picofuse/hw.h>
#include <picofuse/pix.h>
#include <stdbool.h>
#include <stdint.h>

///////////////////////////////////////////////////////////////////////////////
// CONSTANTS

/**
 * @brief The panel's width and height, in landscape, without a config:
 * Waveshare's 7.5inch HD e-Paper HAT's.
 * @ingroup SSD1677
 */
#define DEV_SSD1677_WIDTH 880u
#define DEV_SSD1677_HEIGHT 528u

/**
 * @brief The largest panel the controller drives: its sources and gates.
 * @ingroup SSD1677
 */
#define DEV_SSD1677_MAX_WIDTH 960u
#define DEV_SSD1677_MAX_HEIGHT 680u

///////////////////////////////////////////////////////////////////////////////
// TYPES

/**
 * @brief Opaque SSD1677 handle.
 * @ingroup SSD1677
 */
typedef struct dev_ssd1677_t dev_ssd1677_t;

/**
 * @brief SSD1677 options. Zero for each is its default.
 * @ingroup SSD1677
 */
typedef struct {
  uint16_t width;    ///< in pixels, a multiple of 8, or 0 for 880
  uint16_t height;   ///< in pixels, or 0 for 528
  uint16_t rotation; ///< 0 or 180 degrees
  uint8_t partial;   ///< partial refreshes between full ones: 0 for none, so
                     ///< every refresh is full. The first is always full.
} dev_ssd1677_config_t;

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

/** @name Lifecycle
 * @{ */

/**
 * @brief Initialize an SSD1677 panel over SPI, which waits for the panel to be
 * ready.
 * @ingroup SSD1677
 * @param device SPI device handle, with its own chip select, mode 0.
 * @param dc_pin GPIO handle for `/DC`. Required.
 * @param rst_pin GPIO handle for `/RESET`, or `NULL` if it's reset already.
 * @param busy_pin GPIO handle for `BUSY`, which is pulled down, so without a
 * panel it's never busy. Required.
 * @param config Its size, rotation and partial refreshes, or `NULL` for the
 * defaults.
 * @return SSD1677 handle, or `NULL` on failure, including a size larger than
 * the controller's, a width which isn't a multiple of 8, a rotation other than
 * 0 or 180, or a panel which stays busy.
 */
dev_ssd1677_t *dev_ssd1677_init(hw_deviceio_t *device, hw_gpio_t *dc_pin, hw_gpio_t *rst_pin,
                                hw_gpio_t *busy_pin, const dev_ssd1677_config_t *config);

/**
 * @brief Deinitialize an SSD1677 handle, once the panel isn't busy, and put
 * the panel into deep sleep. The picture stays. Passing `NULL` is a no-op.
 * @ingroup SSD1677
 */
void dev_ssd1677_deinit(dev_ssd1677_t *ssd1677);

/** @} */

///////////////////////////////////////////////////////////////////////////////
// METHODS

/** @name Methods
 * @{ */

/**
 * @brief Get the panel's size.
 * @ingroup SSD1677
 */
void dev_ssd1677_size(const dev_ssd1677_t *ssd1677, pix_size_t *out_size);

/**
 * @brief Return whether the panel is busy, such as refreshing.
 * @ingroup SSD1677
 */
bool dev_ssd1677_busy(const dev_ssd1677_t *ssd1677);

/**
 * @brief Return a pix display for an SSD1677.
 * @ingroup SSD1677
 * @param ssd1677 SSD1677 handle, which has to outlive the display, and isn't
 * deinitialized with it.
 * @return A display of the panel's size, @ref PIX_FMT_MONO, or `NULL`.
 *
 * The display is drawn into a bitmap in ordinary memory, which keeps what's
 * drawn, and each redraw sends the whole bitmap and refreshes the panel, full
 * or partial as its config says. It's ready to be redrawn once the panel isn't
 * busy, and only redrawn when it's changed (see pix_display_invalidate()), so
 * it's best changed all at once.
 */
pix_display_t *dev_ssd1677_display(dev_ssd1677_t *ssd1677);

/** @} */

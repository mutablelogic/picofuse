/**
 * @file uc8151.h
 * @brief UC8151 e-ink display controller driver (SPI).
 * @defgroup UC8151 UC8151
 * @ingroup Display
 *
 * Driver for 296x128 black and white e-ink panels with a UC8151 controller,
 * such as Pimoroni's Pico Inky Pack, over SPI: `/CS`, which the driver drives,
 * `SCL`, `SDA`, `/DC` (data/command), `/RESET`, and `BUSY`, which is low while
 * the panel is busy. A refresh takes about four and a half seconds, with the
 * controller's own waveforms, and the panel keeps its picture without power.
 *
 * Its start-up and refresh follow Pimoroni's UC8151 driver (pimoroni-pico,
 * drivers/uc8151, MIT licence).
 *
 * @code
 * // Pimoroni Pico Inky Pack: SCK GP18, MOSI GP19, CS GP17, /DC GP20, /RESET
 * // GP21 and BUSY GP26, with MISO, which it doesn't use, on GP16
 * hw_deviceio_t *spi = hw_spi_init(0, sck, mosi, miso, NULL, 12000000, NULL);
 * dev_uc8151_t *uc8151 = dev_uc8151_init(spi, cs, dc, rst, busy, NULL);
 * pix_display_t *display = dev_uc8151_display(uc8151);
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
 * @brief The panel's width and height, in landscape.
 * @ingroup UC8151
 */
#define DEV_UC8151_WIDTH 296u
#define DEV_UC8151_HEIGHT 128u

///////////////////////////////////////////////////////////////////////////////
// TYPES

/**
 * @brief Opaque UC8151 handle.
 * @ingroup UC8151
 */
typedef struct dev_uc8151_t dev_uc8151_t;

/**
 * @brief UC8151 options.
 * @ingroup UC8151
 */
typedef struct {
  uint16_t rotation; ///< 0, the default, or 180 degrees
} dev_uc8151_config_t;

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

/** @name Lifecycle
 * @{ */

/**
 * @brief Initialize a UC8151 panel over SPI, which waits for the panel to be
 * ready.
 * @ingroup UC8151
 * @param device SPI device handle, opened without a chip select of its own.
 * @param cs_pin GPIO handle for `/CS`, which the driver holds low through a
 * command and its data. Required.
 * @param dc_pin GPIO handle for `/DC`. Required.
 * @param rst_pin GPIO handle for `/RESET`, or `NULL` if it's reset already.
 * @param busy_pin GPIO handle for `BUSY`, which is pulled up. Required.
 * @param config Its rotation, or `NULL` for none.
 * @return UC8151 handle, or `NULL` on failure, including a rotation other than 0
 * or 180, or a panel which stays busy.
 */
dev_uc8151_t *dev_uc8151_init(hw_deviceio_t *device, hw_gpio_t *cs_pin, hw_gpio_t *dc_pin,
                              hw_gpio_t *rst_pin, hw_gpio_t *busy_pin,
                              const dev_uc8151_config_t *config);

/**
 * @brief Deinitialize a UC8151 handle, once the panel isn't busy. The picture
 * stays. Passing `NULL` is a no-op.
 * @ingroup UC8151
 */
void dev_uc8151_deinit(dev_uc8151_t *uc8151);

/** @} */

///////////////////////////////////////////////////////////////////////////////
// METHODS

/** @name Methods
 * @{ */

/**
 * @brief Get the panel's size, 296x128.
 * @ingroup UC8151
 */
void dev_uc8151_size(const dev_uc8151_t *uc8151, pix_size_t *out_size);

/**
 * @brief Return whether the panel is busy, such as refreshing.
 * @ingroup UC8151
 */
bool dev_uc8151_busy(const dev_uc8151_t *uc8151);

/**
 * @brief Return a pix display for a UC8151.
 * @ingroup UC8151
 * @param uc8151 UC8151 handle, which has to outlive the display, and isn't
 * deinitialized with it.
 * @return A 296x128 display, @ref PIX_FMT_MONO, or `NULL`.
 *
 * The display is drawn into a bitmap in ordinary memory, which keeps what's
 * drawn, and each redraw sends the whole bitmap and refreshes the panel, which
 * takes about four and a half seconds. It's ready to be redrawn once the panel
 * isn't busy, and only redrawn when it's changed (see pix_display_invalidate()),
 * so it's best changed all at once.
 */
pix_display_t *dev_uc8151_display(dev_uc8151_t *uc8151);

/** @} */

/**
 * @file uc8151.h
 * @brief UC8151 e-ink display controller driver (SPI).
 * @defgroup UC8151 UC8151
 * @ingroup Display
 *
 * Driver for 296x128 black and white e-ink panels with a UC8151 controller,
 * such as Pimoroni's Pico Inky Pack, over SPI: `SCL`, `SDA` and `/CS`, which
 * are the SPI device's, `/DC` (data/command), `/RESET`, and `BUSY`, which is
 * low while the panel is busy. The panel keeps its picture without power. A
 * refresh takes about four and a half seconds with the controller's own
 * waveforms, and less with faster ones, which leave a little more of what was
 * there. A partial refresh changes only the part of the panel which was
 * redrawn.
 *
 * Its start-up, waveforms and refreshes follow Pimoroni's UC8151 driver
 * (pimoroni-pico, drivers/uc8151, MIT licence).
 *
 * @code
 * // Pimoroni Pico Inky Pack: SCK GP18, MOSI GP19, CS GP17, /DC GP20, /RESET
 * // GP21 and BUSY GP26, with MISO, which it doesn't use, on GP16
 * hw_deviceio_t *spi = hw_spi_init(0, sck, mosi, miso, cs, 12000000, NULL);
 * dev_uc8151_t *uc8151 = dev_uc8151_init(spi, dc, rst, busy, NULL);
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
 * @brief How fast a UC8151 refreshes: faster leaves a little more of what was
 * there.
 * @ingroup UC8151
 */
typedef enum {
  dev_uc8151_speed_default = 0, ///< the controller's own waveforms, about 4.5s
  dev_uc8151_speed_medium,      ///< about 2s
  dev_uc8151_speed_fast,        ///< about 0.8s
  dev_uc8151_speed_turbo,       ///< about 0.25s
} dev_uc8151_speed_t;

/**
 * @brief UC8151 options. Zero for each is its default.
 * @ingroup UC8151
 */
typedef struct {
  uint16_t rotation;        ///< 0, the default, or 180 degrees
  dev_uc8151_speed_t speed; ///< how fast it refreshes
  uint8_t partial;          ///< partial refreshes between full ones: 0 for none,
                            ///< so every refresh is full. The first is always
                            ///< full. A partial one refreshes the columns which
                            ///< were redrawn, and the rows round them, in eights.
} dev_uc8151_config_t;

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

/** @name Lifecycle
 * @{ */

/**
 * @brief Initialize a UC8151 panel over SPI, which waits for the panel to be
 * ready.
 * @ingroup UC8151
 * @param device SPI device handle, with its own chip select, which it holds
 * through a command and its data.
 * @param dc_pin GPIO handle for `/DC`. Required.
 * @param rst_pin GPIO handle for `/RESET`, or `NULL` if it's reset already.
 * @param busy_pin GPIO handle for `BUSY`, which is pulled up. Required.
 * @param config Its rotation, speed and partial refreshes, or `NULL` for the
 * defaults.
 * @return UC8151 handle, or `NULL` on failure, including a speed which isn't
 * one, a rotation other than 0 or 180, or a panel which stays busy.
 */
dev_uc8151_t *dev_uc8151_init(hw_deviceio_t *device, hw_gpio_t *dc_pin, hw_gpio_t *rst_pin,
                              hw_gpio_t *busy_pin, const dev_uc8151_config_t *config);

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
 * drawn, and each redraw sends the whole bitmap and refreshes the panel, or
 * for a partial refresh what was redrawn, at its config's speed. It's ready to
 * be redrawn once the panel isn't busy, and only redrawn when it's changed (see pix_display_invalidate()),
 * so it's best changed all at once.
 */
pix_display_t *dev_uc8151_display(dev_uc8151_t *uc8151);

/** @} */

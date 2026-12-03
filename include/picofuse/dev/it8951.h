/**
 * @file it8951.h
 * @brief IT8951 e-paper display controller driver (SPI).
 * @defgroup IT8951 IT8951
 * @ingroup Display
 *
 * Driver for e-paper panels with an IT8951 controller, in sixteen grays, such
 * as Waveshare's 9.7inch e-Paper HAT (1200x825), over SPI: `SCL`, `SDA`,
 * `SDO` and `/CS`, which are the SPI device's, `/RESET`, and `HRDY`, which is
 * high while the controller's ready for a transfer. The controller reads the
 * panel's size, and holds its picture: a full refresh of it, which flashes,
 * takes about a second, and a partial one, of only what was redrawn, about half
 * a second in grays, or a third in black and white.
 *
 * Its commands follow ITE's IT8951 programming guide and Waveshare's driver
 * (waveshareteam/IT8951-ePaper).
 *
 * @code
 * // Waveshare's HAT on a Raspberry Pi, with its switch on SPI: SPI0 with CE0,
 * // /RESET GPIO17 and HRDY GPIO24. VCOM's on the panel's cable, e.g. -1.71V.
 * hw_deviceio_t *spi = hw_spi_init_device("/dev/spidev0.0", NULL, 12000000, &config);
 * dev_it8951_t *it8951 = dev_it8951_init(spi, rst, hrdy, &(dev_it8951_config_t){.vcom = 1710});
 * pix_display_t *display = dev_it8951_display(it8951);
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
 * @brief Opaque IT8951 handle.
 * @ingroup IT8951
 */
typedef struct dev_it8951_t dev_it8951_t;

/**
 * @brief IT8951 options. Zero for each is its default.
 * @ingroup IT8951
 */
typedef struct {
  uint16_t rotation; ///< 0 or 180 degrees
  uint16_t vcom;     ///< the panel's VCOM, in negative millivolts, as on its
                     ///< cable (-1.71V is 1710), or 0 for the controller's own
  uint8_t partial;   ///< partial refreshes between full ones: 0 for none, so
                     ///< every refresh is full. The first is always full.
  bool fast;         ///< partial refreshes in black and white, which are faster,
                     ///< rather than sixteen grays
} dev_it8951_config_t;

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

/** @name Lifecycle
 * @{ */

/**
 * @brief Initialize an IT8951 over SPI, which waits for the controller to be
 * ready, reads the panel's size, and sets its VCOM.
 * @ingroup IT8951
 * @param device SPI device handle, with its own chip select, mode 0.
 * @param rst_pin GPIO handle for `/RESET`, or `NULL` if it's reset already.
 * @param hrdy_pin GPIO handle for `HRDY`. Required.
 * @param config Its rotation, VCOM and partial refreshes, or `NULL` for the
 * defaults.
 * @return IT8951 handle, or `NULL` on failure, including a rotation other than
 * 0 or 180, or a controller which isn't ready, or doesn't answer.
 */
dev_it8951_t *dev_it8951_init(hw_deviceio_t *device, hw_gpio_t *rst_pin, hw_gpio_t *hrdy_pin,
                              const dev_it8951_config_t *config);

/**
 * @brief Deinitialize an IT8951 handle, once the panel isn't busy, and put the
 * controller into standby. The picture stays. Passing `NULL` is a no-op.
 * @ingroup IT8951
 */
void dev_it8951_deinit(dev_it8951_t *it8951);

/** @} */

///////////////////////////////////////////////////////////////////////////////
// METHODS

/** @name Methods
 * @{ */

/**
 * @brief Get the panel's size, at its rotation.
 * @ingroup IT8951
 */
void dev_it8951_size(const dev_it8951_t *it8951, pix_size_t *out_size);

/**
 * @brief Return the panel's VCOM, in negative millivolts, or 0 if it can't be
 * read.
 * @ingroup IT8951
 */
uint16_t dev_it8951_vcom(dev_it8951_t *it8951);

/**
 * @brief Return whether the panel is busy, such as refreshing.
 * @ingroup IT8951
 */
bool dev_it8951_busy(dev_it8951_t *it8951);

/**
 * @brief Return a pix display for an IT8951.
 * @ingroup IT8951
 * @param it8951 IT8951 handle, which has to outlive the display, and isn't
 * deinitialized with it.
 * @return A display of the panel's size, @ref PIX_FMT_GRAY4, or `NULL`.
 *
 * The display is drawn into a bitmap in ordinary memory, which keeps what's
 * drawn, and each redraw sends the whole bitmap and refreshes the panel, or for
 * a partial refresh only what was redrawn, its columns rounded out to fours.
 * It's ready to be redrawn once the panel isn't busy, and only redrawn when
 * it's changed (see pix_display_invalidate()).
 */
pix_display_t *dev_it8951_display(dev_it8951_t *it8951);

/** @} */

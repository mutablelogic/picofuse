/**
 * @file presto.h
 * @brief Pimoroni Presto: its display and backlight.
 * @defgroup Presto Presto
 * @ingroup Display
 *
 * Pimoroni's Presto, an RP2350B board with a 480x480 ST7701 panel on a
 * parallel RGB bus, which is fed continuously by PIO and DMA. Its display is
 * 240x240, each pixel doubled across and down, in RGB565 in SRAM: what's drawn
 * shows straight away, without a copy, so a redraw can tear.
 *
 * The panel takes one PIO block whose interrupts are free, two of its state
 * machines and two DMA channels, and runs from interrupts on the core which
 * calls dev_presto_init(). Writing to flash stops it for a moment, as code
 * runs from flash. It's only built for the `pimoroni_presto` board, and
 * dev_presto_init() returns `NULL` everywhere else.
 *
 * @code
 * dev_presto_t *presto = dev_presto_init(0);
 * pix_display_t *display = dev_presto_display(presto); // 240x240
 * hw_led_set_brightness(dev_presto_backlight(presto), 0, 50.0f);
 * @endcode
 */
#pragma once

#include <picofuse/hw.h>
#include <picofuse/pix.h>
#include <stdint.h>

///////////////////////////////////////////////////////////////////////////////
// TYPES

/**
 * @brief Opaque Presto handle.
 * @ingroup Presto
 */
typedef struct dev_presto_t dev_presto_t;

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

/** @name Lifecycle
 * @{ */

/**
 * @brief Start the Presto's display, black, with its backlight on.
 * @ingroup Presto
 * @param rotation 0, or 180 to turn it upside down, which the panel does
 * itself.
 * @return A handle, or `NULL` if @p rotation isn't 0 or 180, it's already
 * started, its pins, a PIO block or DMA channels aren't free, or it isn't a
 * Presto.
 */
dev_presto_t *dev_presto_init(uint16_t rotation);

/**
 * @brief Turn the display and backlight off, and release them.
 * @ingroup Presto
 * @param presto The Presto. A no-op if `NULL`.
 *
 * Must be called on the core which called dev_presto_init(), as only that
 * core can stop the interrupts which run the display - it panics on another.
 */
void dev_presto_deinit(dev_presto_t *presto);

/** @} */

///////////////////////////////////////////////////////////////////////////////
// METHODS

/** @name Methods
 * @{ */

/**
 * @brief Return the display, 240x240 in RGB565.
 * @ingroup Presto
 * @param presto The Presto.
 * @return The display, which is released with the Presto, or `NULL` if
 * @p presto is `NULL`.
 */
pix_display_t *dev_presto_display(dev_presto_t *presto);

/**
 * @brief Return the backlight, a dimmable LED.
 * @ingroup Presto
 * @param presto The Presto.
 * @return The backlight, which is released with the Presto, or `NULL` if
 * @p presto is `NULL`.
 */
hw_led_t *dev_presto_backlight(dev_presto_t *presto);

/** @} */

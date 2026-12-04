/**
 * @file presto.h
 * @brief Pimoroni Presto: its display, backlight, buzzer, touchscreen and SD card slot.
 * @defgroup Presto Presto
 * @ingroup Display FT6236
 *
 * Pimoroni's Presto, an RP2350B board with a 480x480 ST7701 panel on a
 * parallel RGB bus, which is fed continuously by PIO and DMA. Its display is
 * RGB565, at one of two sizes:
 *
 * - 240x240, each pixel doubled across and down, in 115 KB of SRAM: what's
 *   drawn shows straight away, without a copy, so a redraw can tear.
 * - 480x480, in two framebuffers in PSRAM (see sys_mem_psram()), which take
 *   turns to be shown, swapping at the end of a frame, so a redraw doesn't
 *   tear. Each row's streamed from PSRAM into a ring of rows in SRAM well
 *   before it's sent, which with the timing it takes about 40 KB of SRAM. The
 *   panel takes under 60% of what PSRAM can read, which leaves less for
 *   drawing, which is slower than in SRAM.
 *
 * The panel shows as many frames a second as it safely can, which follow from
 * the size and the system clock, which dev_presto_init() can set: at 480,
 * about 35 at 150 MHz, and 47 at 200 MHz, which is faster than the RP2350's
 * 150 MHz rating; at 240, about 57 and 63. How often the display's redrawn is
 * up to pix - see pix_display_set_interval().
 *
 * The panel takes one PIO block whose first interrupt is free, two of its
 * state machines and four DMA channels (five at 480). DMA keeps it going, with
 * an interrupt a frame, and at 480 a row, on the core which calls
 * dev_presto_init(), which can be held up for a while without it showing, by
 * other interrupts, or the other core. Writing to flash stops it for a moment. It's only built for the `pimoroni_presto` board, and
 * dev_presto_init() and dev_presto_sdcard_init() return `NULL` everywhere else.
 *
 * @code
 * dev_presto_config_t config = {.size = dev_presto_size_480,
 *                               .clock = dev_presto_clock_200mhz};
 * dev_presto_t *presto = dev_presto_init(&config);
 * pix_display_t *display = dev_presto_display(presto); // 480x480
 * hw_led_set_brightness(dev_presto_backlight(presto), 0, 50.0f);
 * @endcode
 */
#pragma once

#include <picofuse/hid.h>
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

/**
 * @brief The display's size - see @ref Presto.
 * @ingroup Presto
 */
typedef enum {
  dev_presto_size_240 = 0, ///< 240x240, doubled to the panel, in SRAM
  dev_presto_size_480,     ///< 480x480, in two framebuffers in PSRAM
} dev_presto_size_t;

/**
 * @brief The system clock which dev_presto_init() sets.
 * @ingroup Presto
 */
typedef enum {
  dev_presto_clock_keep = 0, ///< As it is
  dev_presto_clock_150mhz,   ///< 150 MHz, the RP2350's rating
  dev_presto_clock_200mhz,   ///< 200 MHz, faster than its rating
} dev_presto_clock_t;

/**
 * @brief How a Presto's display starts. Zero for each is its default.
 * @ingroup Presto
 */
typedef struct {
  dev_presto_size_t size;   ///< 240x240, the default, or 480x480
  uint16_t rotation;        ///< 0, or 180 to turn it upside down, which the panel does itself
  dev_presto_clock_t clock; ///< The system clock to set, or as it is
} dev_presto_config_t;

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

/** @name Lifecycle
 * @{ */

/**
 * @brief Start the Presto's display, black, with its backlight on.
 * @ingroup Presto
 * @param config How it starts, or `NULL` for the defaults: 240x240, upright,
 * at the system clock as it is.
 * @return A handle, or `NULL` if the size, rotation or clock isn't one of
 * those allowed, the system clock can't be set, it's already started, its pins, a
 * PIO block or DMA channels aren't free, there isn't the memory for its
 * framebuffers, or it isn't a Presto.
 *
 * Setting the system clock changes the clock of peripherals such as UARTs,
 * SPI and PWM, so call it before they're set up. USB and timers don't change.
 */
dev_presto_t *dev_presto_init(const dev_presto_config_t *config);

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
 * @brief Return the display, 240x240 or 480x480 in RGB565.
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

/**
 * @brief Return the buzzer, a piezo on GP43.
 * @ingroup Presto
 * @param presto The Presto.
 * @return The buzzer, which is released with the Presto, or `NULL` if
 * @p presto is `NULL`.
 */
hw_buzzer_t *dev_presto_buzzer(dev_presto_t *presto);

/**
 * @brief Start the SD card slot, on SPI0 with the card's chip select on GP39,
 * apart from the display, so it can be used without it.
 * @ingroup Presto
 * @return The slot as a block device (see sdcard.h), which has no blocks
 * until a card's inserted, which hw_poll() checks for, or `NULL` if it's
 * started already, its pins are in use, or it isn't a Presto.
 *
 * Read and write it as any SD card, and mount it as a volume (see
 * fs/volume.h).
 */
hw_block_t *dev_presto_sdcard_init(void);

/**
 * @brief Release the SD card slot, and its SPI device and pins, after any
 * volume on it.
 * @ingroup Presto
 * @param sdcard The slot, from dev_presto_sdcard_init(), or `NULL`.
 */
void dev_presto_sdcard_deinit(hw_block_t *sdcard);

/**
 * @brief Register the touchscreen as a HID touch source.
 * @ingroup Presto
 * @param presto The Presto.
 * @param instance HID instance that owns the registration.
 * @param userdata Opaque user data retrievable via hid_device_userdata().
 * @return The HID device, or `NULL` if @p presto or @p instance is `NULL`,
 * it's already registered, or the touch controller doesn't answer.
 *
 * The touchscreen's FT6236 controller, on I2C1 at 0x48 with its interrupt on
 * GP32, is set up the first time this is called. Touches are
 * hid_event_type_touch events, in the display's pixels - halved at 240x240,
 * and turned at 180 - for up to two fingers, in slots 0 and 1. A lift is at
 * the point it was last touched. hid_deregister() stops them, and
 * dev_presto_deinit() deregisters it, if it's still registered.
 */
hid_device_t *dev_presto_register_hid(dev_presto_t *presto, hid_t *instance, void *userdata);

/** @} */

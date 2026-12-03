/**
 * @file sdcard.h
 * @brief SD card interface
 * @defgroup SDCARD SD Card
 * @ingroup Block
 *
 * An SD card on SPI, as a block device (see block.h) of 512-byte blocks, read
 * and written with hw_block_read() and hw_block_write(), and released with
 * hw_block_deinit(). SD (SDSC), SDHC and SDXC cards are supported; MMC isn't.
 *
 * The SPI device is configured here, with hw_spi_set_config(): mode 0, 8 bits,
 * and a fill of 0xFF, as SD cards must be sent 0xFF while they're read from;
 * at 400 kHz to initialise the card, then at @ref HW_SDCARD_BAUD_RATE. A
 * command keeps chip select low across its response and data, so the card's
 * chip select is the SPI device's GPIO (the `cs_pin` of hw_spi_init(), or on
 * Linux, of hw_spi_init_device()), which is held asserted while the device is
 * locked (hw_deviceio_lock()): from the start to the end of each command.
 * spidev's own chip select can't be held, so on Linux, the device needs a
 * GPIO for it. The device's configured again as each begins, so it can be
 * shared with other drivers, which configure it otherwise. Clocks the card
 * wants deselected, at power-up and after each command, are sent with chip
 * select's polarity reversed, which raises it.
 *
 * hw_poll() checks each card every @ref HW_SDCARD_POLL_MS: whether one that's
 * ready still answers, and whether one has been inserted, which it initialises.
 * While there's no card, it has no blocks.
 *
 * SD cards don't need erasing before they're written, so hw_block_erase()
 * does nothing and succeeds.
 *
 * @code
 *   // On a Pimoroni Presto: SPI0, with chip select on GPIO 39
 *   hw_deviceio_t *spi = hw_spi_init(PRESTO_SD_SPI,
 *       hw_gpio_init(0, PRESTO_SD_SCK_PIN, hw_gpio_spi),
 *       hw_gpio_init(0, PRESTO_SD_MOSI_PIN, hw_gpio_spi),
 *       hw_gpio_init(0, PRESTO_SD_MISO_PIN, hw_gpio_spi),
 *       hw_gpio_init(0, PRESTO_SD_CS_PIN, hw_gpio_output), 400000, NULL);
 *   hw_block_t *card = hw_sdcard_init(spi);
 *   if (hw_sdcard_status(card) & hw_sdcard_ready) {
 *     uint8_t block[512];
 *     hw_block_read(card, 0, block);
 *   }
 * @endcode
 */
#pragma once
#include "block.h"
#include "deviceio.h"
#include "gpio.h"
#include "spi.h"

///////////////////////////////////////////////////////////////////////////////
// CONSTANTS

/**
 * @brief The SPI speed once a card's initialised, in Hz.
 * @ingroup SDCARD
 *
 * 25 MHz is SD's default speed. Override by defining `HW_SDCARD_BAUD_RATE` at
 * compile time, for long wires.
 */
#ifndef HW_SDCARD_BAUD_RATE
#define HW_SDCARD_BAUD_RATE 25000000u
#endif

/**
 * @brief How often hw_poll() checks a card for removal and insertion, in ms.
 * @ingroup SDCARD
 *
 * Override by defining `HW_SDCARD_POLL_MS` at compile time.
 */
#ifndef HW_SDCARD_POLL_MS
#define HW_SDCARD_POLL_MS 1000u
#endif

///////////////////////////////////////////////////////////////////////////////
// TYPES

/**
 * @brief An SD card's state, as flags.
 * @ingroup SDCARD
 */
typedef enum {
  hw_sdcard_inserted = (1 << 0), ///< A card's been inserted, and initialised: reported once.
  hw_sdcard_removed = (1 << 1),  ///< No card answers.
  hw_sdcard_ready = (1 << 2),    ///< Initialised, and can be read and written.
  hw_sdcard_hc = (1 << 3),       ///< SDHC/SDXC: addressed by block, not byte.
  hw_sdcard_error = (1 << 4),    ///< The last read or write failed.
} hw_sdcard_status_t;

/**
 * @brief Called when an SD card's state changes.
 * @ingroup SDCARD
 * @param sdcard The card.
 * @param status Its state now.
 * @param userdata As given to hw_sdcard_set_callback().
 *
 * Called from hw_poll() when a card's inserted and initialised, or removed,
 * and from the read or write which fails, or first succeeds after a failure.
 * It may read and write the card itself, but from a read or write, not use a
 * filesystem volume on it (see fs/volume.h), whose call that is.
 */
typedef void (*hw_sdcard_callback_t)(hw_block_t *sdcard,
                                     hw_sdcard_status_t status,
                                     const void *userdata);

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

/** @name Lifecycle
 * @{ */

/**
 * @brief Initialise an SD card on SPI.
 * @ingroup SDCARD
 * @param deviceio The SPI device, made with the card's chip select as a GPIO.
 * It's slowed to 400 kHz to initialise the card, then sped up to
 * @ref HW_SDCARD_BAUD_RATE, and stays the caller's to deinitialise, after
 * the card.
 * @return The card's slot as a block device, or `NULL` if the device isn't
 * SPI, or the block pool is full.
 *
 * Without a card, or with one that doesn't respond as an SD card, it's
 * returned with no blocks, and hw_sdcard_status() says which; hw_poll() then
 * initialises a card once it's inserted.
 */
hw_block_t *hw_sdcard_init(hw_deviceio_t *deviceio);

/**
 * @brief Set the function called when a card's state changes.
 * @ingroup SDCARD
 * @param sdcard The card, from hw_sdcard_init().
 * @param callback The function, or `NULL` for none.
 * @param userdata Passed to it.
 */
void hw_sdcard_set_callback(hw_block_t *sdcard, hw_sdcard_callback_t callback,
                            const void *userdata);

/** @} */

///////////////////////////////////////////////////////////////////////////////
// PROPERTIES

/** @name Properties
 * @{ */

/**
 * @brief A card's state.
 * @ingroup SDCARD
 * @param sdcard The card, from hw_sdcard_init().
 * @return Its flags, or `0` if it isn't an SD card.
 */
hw_sdcard_status_t hw_sdcard_status(const hw_block_t *sdcard);

/** @} */

/**
 * @file i2s.h
 * @brief I2S audio
 * @defgroup I2S I2S
 * @ingroup Hardware
 *
 * Stereo 16-bit audio over I2S. Out, to a DAC such as the PCM5100A on
 * Pimoroni's Pico Audio Pack (data on GP9, BCLK on GP10 and LRCLK on GP11);
 * in, from an I2S microphone or ADC, is to come, as hw_i2s_init_in().
 * It's raw frames, at a fixed rate: each a 32-bit word, the left sample in
 * its bottom 16 bits and the right in its top 16 (so in memory, on a
 * little-endian chip, an int16_t pair: left then right). Formats, buffering and
 * a portable interface are the snd module's.
 *
 * On a Pico, a PIO state machine clocks the frames out, fed by DMA from a
 * ring of partitions. Once a partition's been sent, the callback fills it
 * again, from an interrupt. Elsewhere there's no I2S: hw_i2s_init_out()
 * returns NULL.
 *
 * @code
 * static void fill(hw_i2s_t *i2s, uint32_t *frames, size_t count, void *userdata) {
 *   for (size_t i = 0; i < count; i++) {
 *     frames[i] = 0; // silence: right << 16 | left
 *   }
 * }
 *
 * hw_gpio_t *data = hw_gpio_init(0, 9, hw_gpio_none);
 * hw_gpio_t *bclk = hw_gpio_init(0, 10, hw_gpio_none);
 * hw_gpio_t *lrclk = hw_gpio_init(0, 11, hw_gpio_none);
 * hw_i2s_config_t config = {.rate = 44100};
 * hw_i2s_t *i2s = hw_i2s_init_out(data, bclk, lrclk, &config, fill, NULL);
 * ...
 * hw_i2s_deinit(i2s); // and the pins
 * @endcode
 */
#pragma once
#include "gpio.h"
#include <stddef.h>
#include <stdint.h>

///////////////////////////////////////////////////////////////////////////////
// CONSTANTS

/**
 * @def HW_I2S_CAPACITY
 * @ingroup I2S
 * @brief Maximum number of I2S inputs and outputs at once.
 */
#ifndef HW_I2S_CAPACITY
#define HW_I2S_CAPACITY 2u
#endif

/**
 * @def HW_I2S_DEFAULT_FRAMES
 * @ingroup I2S
 * @brief Frames in a partition, when the config doesn't say: 256 is about
 * 6 ms at 44.1 kHz.
 */
#ifndef HW_I2S_DEFAULT_FRAMES
#define HW_I2S_DEFAULT_FRAMES 256u
#endif

/**
 * @def HW_I2S_DEFAULT_PARTITIONS
 * @ingroup I2S
 * @brief Partitions in the ring, when the config doesn't say.
 */
#ifndef HW_I2S_DEFAULT_PARTITIONS
#define HW_I2S_DEFAULT_PARTITIONS 3u
#endif

///////////////////////////////////////////////////////////////////////////////
// TYPES

/**
 * @brief An I2S input or output.
 * @ingroup I2S
 * @headerfile i2s.h picofuse/hw.h
 */
typedef struct hw_i2s_t hw_i2s_t;

/**
 * @brief For an output, fills frames to be sent.
 * @ingroup I2S
 * @param i2s The input or output.
 * @param frames The frames: each the left sample in the bottom 16 bits and
 * the right in the top 16.
 * @param count How many.
 * @param userdata As given when it was initialized.
 *
 * Called from an interrupt, once a partition's been sent, so it must
 * return quickly. What it doesn't fill is sent as it was, so zero what
 * there's nothing for. The partition's sent again after the others, which
 * is how long it has.
 */
typedef void (*hw_i2s_callback_t)(hw_i2s_t *i2s, uint32_t *frames, size_t count,
                                  void *userdata);

/**
 * @brief An I2S input or output's configuration.
 * @ingroup I2S
 */
typedef struct {
  uint32_t rate;     ///< Frames a second, such as 44100 or 48000
  size_t frames;     ///< Frames in a partition, or 0 for HW_I2S_DEFAULT_FRAMES
  size_t partitions; ///< Partitions in the ring, at least 2, or 0 for
                     ///< HW_I2S_DEFAULT_PARTITIONS
} hw_i2s_config_t;

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

/**
 * @brief Start an I2S output.
 * @ingroup I2S
 * @param data The data pin.
 * @param bclk The bit clock's pin.
 * @param lrclk The word (left/right) clock's pin, next to the bit clock's,
 * on either side.
 * @param config The rate, and the ring's size.
 * @param callback Fills each partition once it's been sent.
 * @param userdata Passed to the callback.
 * @return The output, sending silence until the callback fills a partition,
 * or NULL if an argument's missing or wrong, the clocks' pins aren't next to
 * each other, there's no state machine or DMA channel free, or there's no
 * I2S on this platform. The output owns the pins from here, and
 * hw_i2s_deinit() releases them; if it's NULL, they're left as they were.
 */
hw_i2s_t *hw_i2s_init_out(hw_gpio_t *data, hw_gpio_t *bclk, hw_gpio_t *lrclk,
                          const hw_i2s_config_t *config, hw_i2s_callback_t callback,
                          void *userdata);

/**
 * @brief Stop an I2S input or output, and release its pins.
 * @ingroup I2S
 * @param i2s The input or output, or NULL. Not from its own callback.
 */
void hw_i2s_deinit(hw_i2s_t *i2s);

///////////////////////////////////////////////////////////////////////////////
// PROPERTIES

/**
 * @brief The rate frames actually go at, which the clock's divider
 * makes slightly different from the one asked for.
 * @ingroup I2S
 * @param i2s The input or output.
 * @return Frames a second, or 0 if @p i2s is NULL.
 */
uint32_t hw_i2s_rate(const hw_i2s_t *i2s);

/**
 * @file output.h
 * @brief Sound output
 * @defgroup SoundOutput Output
 * @ingroup Sound
 *
 * Plays 16-bit samples at a fixed rate, which a callback fills a block at a
 * time as they're needed: interleaved, left then right, when there are two
 * channels. On a Pico, through an I2S DAC, such as Pimoroni's Pico Audio
 * Pack's, with snd_output_init_i2s(); a mono output sends each sample to both
 * channels. On a Mac or Linux, through SDL3's default playback device, with
 * snd_output_init(), which converts the rate and channels to the device's own.
 *
 * @code
 * static void fill(snd_output_t *output, int16_t *samples, size_t frames,
 *                  void *userdata) {
 *   for (size_t i = 0; i < frames; i++) {
 *     samples[i] = next_sample(); // mono: one sample a frame
 *   }
 * }
 *
 * snd_config_t config = {.rate = 44100, .channels = 1};
 * snd_output_t *output = snd_output_init(&config, fill, NULL);
 * ...
 * snd_output_deinit(output);
 * @endcode
 */
#pragma once
#include "../hw/gpio.h"
#include <stddef.h>
#include <stdint.h>

///////////////////////////////////////////////////////////////////////////////
// CONSTANTS

/**
 * @def SND_OUTPUT_CAPACITY
 * @ingroup SoundOutput
 * @brief Maximum number of sound outputs at once.
 */
#ifndef SND_OUTPUT_CAPACITY
#define SND_OUTPUT_CAPACITY 2u
#endif

/**
 * @def SND_DEFAULT_FRAMES
 * @ingroup SoundOutput
 * @brief Frames the callback fills at a time, when the config doesn't say:
 * 256 is about 6 ms at 44.1 kHz.
 */
#ifndef SND_DEFAULT_FRAMES
#define SND_DEFAULT_FRAMES 256u
#endif

///////////////////////////////////////////////////////////////////////////////
// TYPES

/**
 * @brief A sound output.
 * @ingroup SoundOutput
 * @headerfile output.h picofuse/snd.h
 */
typedef struct snd_output_t snd_output_t;

/**
 * @brief A sound output's configuration.
 * @ingroup SoundOutput
 */
typedef struct {
  uint32_t rate;    ///< Frames a second, such as 44100 or 48000
  uint8_t channels; ///< 1 for mono, 2 for stereo, or 0 for stereo
  size_t frames;    ///< Frames the callback fills at a time, at most, or 0 for
                    ///< SND_DEFAULT_FRAMES
} snd_config_t;

/**
 * @brief Fills samples to be played.
 * @ingroup SoundOutput
 * @param output The output.
 * @param samples The samples to fill, zeroed: a frame's one sample for mono,
 * or two, left then right, for stereo.
 * @param frames How many frames, up to the config's.
 * @param userdata As given to the output's init.
 *
 * Called as samples are needed: on a Pico from an interrupt, elsewhere from
 * SDL's audio thread. So it must return quickly, and not deinit the output.
 * What it doesn't fill is silence.
 */
typedef void (*snd_output_callback_t)(snd_output_t *output, int16_t *samples,
                                      size_t frames, void *userdata);

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

/**
 * @brief Start playing through the default playback device.
 * @ingroup SoundOutput
 * @param config The rate, channels and how many frames the callback fills.
 * @param callback Fills the samples.
 * @param userdata Passed to the callback.
 * @return The output, or NULL if an argument's missing or wrong, there's no
 * device, or no default one on this platform (a Pico's, which has
 * snd_output_init_i2s()), or SDL3 wasn't found when picofuse was built.
 */
snd_output_t *snd_output_init(const snd_config_t *config,
                              snd_output_callback_t callback, void *userdata);

/**
 * @brief Start playing through an I2S DAC.
 * @ingroup SoundOutput
 * @param data The data pin.
 * @param bclk The bit clock's pin.
 * @param lrclk The word clock's pin, next to the bit clock's, on either side.
 * @param config The rate, channels and how many frames the callback fills.
 * @param callback Fills the samples.
 * @param userdata Passed to the callback.
 * @return The output, or NULL as for hw_i2s_init_out(): only a Pico has I2S.
 * The output owns the pins from here, and snd_output_deinit() releases them;
 * if it's NULL, they're left as they were.
 */
snd_output_t *snd_output_init_i2s(hw_gpio_t *data, hw_gpio_t *bclk,
                                  hw_gpio_t *lrclk, const snd_config_t *config,
                                  snd_output_callback_t callback,
                                  void *userdata);

/**
 * @brief Stop playing, and release the output's pins.
 * @ingroup SoundOutput
 * @param output The output, or NULL. Not from its own callback.
 */
void snd_output_deinit(snd_output_t *output);

///////////////////////////////////////////////////////////////////////////////
// PROPERTIES

/**
 * @brief The rate the output plays at, which for I2S, the clock's divider
 * makes slightly different from the one asked for.
 * @ingroup SoundOutput
 * @param output The output.
 * @return Frames a second, or 0 if @p output is NULL.
 */
uint32_t snd_output_rate(const snd_output_t *output);

/**
 * @brief The output's channels.
 * @ingroup SoundOutput
 * @param output The output.
 * @return 1 or 2, or 0 if @p output is NULL.
 */
uint8_t snd_output_channels(const snd_output_t *output);

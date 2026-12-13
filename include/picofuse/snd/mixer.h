/**
 * @file mixer.h
 * @brief Sound mixer
 * @defgroup SoundMixer Mixer
 * @ingroup Sound
 *
 * A mixer adds up its voices' samples, a block at a time, for an output: it's
 * the output's callback, snd_mixer_fill(), with the mixer as its userdata.
 * What's too loud is bent rather than clipped: up to 7/8 of full scale a
 * sample's as it is, and above that it curves towards full scale, so a few
 * loud voices together are softened, not distorted. Many voices at once can
 * be turned down together with snd_mixer_set_gain().
 *
 * @code
 * snd_config_t config = {.rate = 44100, .channels = 1};
 * snd_mixer_t *mixer = snd_mixer_init(&config);
 * snd_output_t *output = snd_output_init(&config, snd_mixer_fill, mixer);
 *
 * // A dial tone: two sines at once
 * snd_voice_t *a = snd_voice_init_wave(mixer, snd_wave_sine, 350.0f, 0.4f);
 * snd_voice_t *b = snd_voice_init_wave(mixer, snd_wave_sine, 440.0f, 0.4f);
 * snd_voice_start(a);
 * snd_voice_start(b);
 * ...
 * snd_output_deinit(output);
 * snd_mixer_deinit(mixer); // and its voices
 * @endcode
 */
#pragma once
#include "output.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

///////////////////////////////////////////////////////////////////////////////
// CONSTANTS

/**
 * @def SND_MIXER_CAPACITY
 * @ingroup SoundMixer
 * @brief Maximum number of mixers at once.
 */
#ifndef SND_MIXER_CAPACITY
#define SND_MIXER_CAPACITY 2u
#endif

/**
 * @def SND_MIXER_VOICES
 * @ingroup SoundMixer
 * @brief Maximum number of voices in a mixer.
 */
#ifndef SND_MIXER_VOICES
#define SND_MIXER_VOICES 8u
#endif

/**
 * @def SND_MIXER_GAIN_MAX
 * @ingroup SoundMixer
 * @brief The most a mixer's gain can be.
 */
#define SND_MIXER_GAIN_MAX 2.0f

///////////////////////////////////////////////////////////////////////////////
// TYPES

/**
 * @brief A mixer.
 * @ingroup SoundMixer
 * @headerfile mixer.h picofuse/snd.h
 */
typedef struct snd_mixer_t snd_mixer_t;

///////////////////////////////////////////////////////////////////////////////
// MIXER

/**
 * @brief Make a mixer.
 * @ingroup SoundMixer
 * @param config The rate, channels and frames at a time, as the output's.
 * @return The mixer, silent until a voice is started, or NULL if the config's
 * missing or wrong, or there's no memory or mixer free.
 */
snd_mixer_t *snd_mixer_init(const snd_config_t *config);

/**
 * @brief Free a mixer, and its voices.
 * @ingroup SoundMixer
 * @param mixer The mixer, or NULL. Not while an output's still using it.
 */
void snd_mixer_deinit(snd_mixer_t *mixer);

/**
 * @brief Change a mixer's gain, ramping to it from its next block.
 * @ingroup SoundMixer
 * @param mixer The mixer.
 * @param gain From 0, silent, to SND_MIXER_GAIN_MAX. It's 1 when the mixer's
 * made.
 * @return Whether it's changed: false if the mixer's NULL or deinitialized,
 * or the gain's out of range.
 *
 * It scales every voice's level, as a voice's own gain does, and is ramped to
 * as that is.
 */
bool snd_mixer_set_gain(snd_mixer_t *mixer, float gain);

/**
 * @brief Mix the voices playing: an output's callback.
 * @ingroup SoundMixer
 * @param output The output, or NULL.
 * @param samples The samples to fill, interleaved for stereo.
 * @param frames How many frames.
 * @param mixer The mixer, as the output's userdata.
 *
 * An output with other channels than the mixer's is filled with silence, and
 * nothing's mixed. With a NULL output, it's filled as the mixer's channels.
 */
void snd_mixer_fill(snd_output_t *output, int16_t *samples, size_t frames,
                    void *mixer);

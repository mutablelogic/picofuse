/**
 * @file mixer.h
 * @brief Sound mixer and voices
 * @defgroup SoundMixer Mixer
 * @ingroup Sound
 *
 * A mixer adds up its voices' samples, a block at a time, for an output: it's
 * the output's callback, snd_mixer_fill(), with the mixer as its userdata. A
 * voice makes a sound, such as a sine wave, and plays once it's started, until
 * it's stopped. The mixer clips what's too loud, so voices' gains should add
 * up to at most 1.
 *
 * Starting and stopping a voice, and changing its frequency, gain or pan,
 * take effect from the mixer's next block. It fades in and out over
 * SND_MIXER_FADE_MS, and a change of gain or pan ramps as fast, so that it
 * doesn't click. A change of frequency keeps the wave's phase. A voice is
 * changed from one thread at a time, though the mixer can be mixing it.
 *
 * @code
 * snd_config_t config = {.rate = 44100, .channels = 1};
 * snd_mixer_t *mixer = snd_mixer_init(&config);
 * snd_output_t *output = snd_output_init(&config, snd_mixer_fill, mixer);
 *
 * // A dial tone: two sines at once
 * snd_voice_t *a = snd_voice_init_sine(mixer, 350.0f, 0.4f);
 * snd_voice_t *b = snd_voice_init_sine(mixer, 440.0f, 0.4f);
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
 * @def SND_MIXER_FADE_MS
 * @ingroup SoundMixer
 * @brief How long a voice takes to fade in when it's started, and out when
 * it's stopped, in milliseconds.
 */
#ifndef SND_MIXER_FADE_MS
#define SND_MIXER_FADE_MS 5u
#endif

///////////////////////////////////////////////////////////////////////////////
// TYPES

/**
 * @brief A mixer.
 * @ingroup SoundMixer
 * @headerfile mixer.h picofuse/snd.h
 */
typedef struct snd_mixer_t snd_mixer_t;

/**
 * @brief A voice in a mixer.
 * @ingroup SoundMixer
 * @headerfile mixer.h picofuse/snd.h
 */
typedef struct snd_voice_t snd_voice_t;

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
 * @brief Mix the voices playing: an output's callback.
 * @ingroup SoundMixer
 * @param output The output, which isn't used: it can be NULL.
 * @param samples The samples to fill, interleaved for stereo.
 * @param frames How many frames.
 * @param mixer The mixer, as the output's userdata.
 */
void snd_mixer_fill(snd_output_t *output, int16_t *samples, size_t frames,
                    void *mixer);

///////////////////////////////////////////////////////////////////////////////
// VOICES

/**
 * @brief Add a sine wave to a mixer, stopped.
 * @ingroup SoundMixer
 * @param mixer The mixer.
 * @param frequency Its frequency in Hz, above 0 and below half the rate.
 * @param gain Its gain, from 0 to 1.
 * @return The voice, or NULL if an argument's wrong, or the mixer has
 * SND_MIXER_VOICES already.
 */
snd_voice_t *snd_voice_init_sine(snd_mixer_t *mixer, float frequency,
                                 float gain);

/**
 * @brief Remove a voice from its mixer.
 * @ingroup SoundMixer
 * @param voice The voice, or NULL. Not to be used again.
 *
 * If it's playing, or still fading out, it fades out first: its slot's free
 * for another voice once it has, which needs the mixer to be filling.
 */
void snd_voice_deinit(snd_voice_t *voice);

/**
 * @brief Start playing a voice, from the mixer's next block.
 * @ingroup SoundMixer
 * @param voice The voice, or NULL.
 */
void snd_voice_start(snd_voice_t *voice);

/**
 * @brief Stop playing a voice, from the mixer's next block, fading out.
 * @ingroup SoundMixer
 * @param voice The voice, or NULL.
 */
void snd_voice_stop(snd_voice_t *voice);

/**
 * @brief Change a voice's frequency, from the mixer's next block.
 * @ingroup SoundMixer
 * @param voice The voice.
 * @param frequency Its frequency in Hz, above 0 and below half the rate.
 * @return Whether it's changed: false if the voice is NULL or deinitialized,
 * or the frequency's out of range.
 */
bool snd_voice_set_frequency(snd_voice_t *voice, float frequency);

/**
 * @brief Change a voice's gain, ramping to it from the mixer's next block.
 * @ingroup SoundMixer
 * @param voice The voice.
 * @param gain Its gain, from 0 to 1.
 * @return Whether it's changed: false if the voice is NULL or deinitialized,
 * or the gain's out of range.
 */
bool snd_voice_set_gain(snd_voice_t *voice, float gain);

/**
 * @brief Change a voice's pan, ramping to it from the mixer's next block.
 * @ingroup SoundMixer
 * @param voice The voice.
 * @param pan From -1, left, through 0, both, to 1, right: the channel it's
 * panned away from is turned down, and the other stays at the voice's gain.
 * A mono mixer ignores it. It's 0 when the voice is initialized.
 * @return Whether it's changed: false if the voice is NULL or deinitialized,
 * or the pan's out of range.
 */
bool snd_voice_set_pan(snd_voice_t *voice, float pan);

/**
 * @brief Whether a voice is playing.
 * @ingroup SoundMixer
 * @param voice The voice.
 * @return Whether it's been started, and if it's been stopped since, whether
 * it's still fading out; false if it's NULL.
 */
bool snd_voice_playing(const snd_voice_t *voice);

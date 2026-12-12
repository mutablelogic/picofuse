/**
 * @file voice.h
 * @brief Sound voices
 * @defgroup SoundVoice Voices
 * @ingroup Sound
 *
 * A voice makes a sound in a mixer, such as a sine wave, and plays once it's
 * started, until it's stopped. Starting and stopping it take effect from the
 * mixer's next block, shaped by its envelope (see snd_voice_set_envelope()):
 * without one, it fades in and out over SND_MIXER_FADE_MS, so that it doesn't
 * click. A voice is changed from one thread at a time, though the
 * mixer can be mixing it.
 */
#pragma once
#include "mixer.h"
#include <stdbool.h>

///////////////////////////////////////////////////////////////////////////////
// CONSTANTS

/**
 * @def SND_MIXER_FADE_MS
 * @ingroup SoundVoice
 * @brief How long a voice without an envelope takes to fade in when it's
 * started, and out when it's stopped, and how long a change of gain or pan
 * takes to ramp to, in milliseconds.
 */
#ifndef SND_MIXER_FADE_MS
#define SND_MIXER_FADE_MS 5u
#endif

///////////////////////////////////////////////////////////////////////////////
// TYPES

/**
 * @brief A voice in a mixer.
 * @ingroup SoundVoice
 * @headerfile voice.h picofuse/snd.h
 */
typedef struct snd_voice_t snd_voice_t;

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

/**
 * @brief Add a sine wave to a mixer, stopped.
 * @ingroup SoundVoice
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
 * @ingroup SoundVoice
 * @param voice The voice, or NULL. Not to be used again.
 *
 * If it's playing, or still releasing, it's released first: its slot's free
 * for another voice once it has, which needs the mixer to be filling.
 */
void snd_voice_deinit(snd_voice_t *voice);

///////////////////////////////////////////////////////////////////////////////
// PLAYING

/**
 * @brief Start playing a voice, from the mixer's next block.
 * @ingroup SoundVoice
 * @param voice The voice, or NULL.
 */
void snd_voice_start(snd_voice_t *voice);

/**
 * @brief Stop playing a voice, from the mixer's next block, releasing it.
 * @ingroup SoundVoice
 * @param voice The voice, or NULL.
 */
void snd_voice_stop(snd_voice_t *voice);

/**
 * @brief Whether a voice is playing.
 * @ingroup SoundVoice
 * @param voice The voice.
 * @return Whether it's been started, and if it's been stopped since, whether
 * it's still releasing; false if it's NULL.
 */
bool snd_voice_playing(const snd_voice_t *voice);

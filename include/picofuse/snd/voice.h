/**
 * @file voice.h
 * @brief Sound voices
 * @defgroup SoundVoice Voices
 * @ingroup Sound
 *
 * A voice makes a sound in a mixer, a wave, a sample or a stream, and plays once
 * it's started, until it's stopped. Starting and stopping it take effect from
 * the mixer's next block, shaped by its envelope (see
 * snd_voice_set_envelope()): without one, it fades in and out over
 * SND_MIXER_FADE_MS, so that it doesn't click. A voice is changed from one
 * thread at a time, though the mixer can be mixing it.
 */
#pragma once
#include "mixer.h"
#include "stream.h"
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
 * @brief A voice's wave.
 * @ingroup SoundVoice
 * @headerfile voice.h picofuse/snd.h
 *
 * A square, saw or triangle's edges and corners are smoothed, so they don't
 * fold back down as tones out of tune with the note: they're clean up to
 * high notes, a little duller than their sharp-edged shapes.
 */
typedef enum {
  snd_wave_sine = 0, ///< Pure
  snd_wave_square,   ///< Hollow: odd harmonics. See snd_voice_set_duty()
  snd_wave_saw,      ///< Bright and buzzy: every harmonic, rising each turn
  snd_wave_triangle, ///< Soft: odd harmonics, falling away fast
  snd_wave_noise,    ///< A random level, held for each turn of the frequency
} snd_wave_t;

/**
 * @brief A sample: 16-bit mono audio in memory, the caller's.
 * @ingroup SoundVoice
 * @headerfile voice.h picofuse/snd.h
 *
 * Its samples aren't copied, so they stay put, unchanged, while a voice plays
 * them. With a root frequency, a voice playing it can be set to another
 * frequency, which plays it faster or slower: an octave up is twice as fast,
 * and lasts half as long.
 */
typedef struct {
  const int16_t *samples; ///< Its samples, a frame each
  size_t length;          ///< How many
  uint32_t rate;          ///< Frames a second, as it was recorded
  float root; ///< The frequency it plays as recorded, in Hz, or 0 for none
  bool loop;  ///< Whether it plays from loop_start again at its end
  size_t loop_start; ///< Where it loops back to, before its length
} snd_sample_t;

/**
 * @brief A voice in a mixer.
 * @ingroup SoundVoice
 * @headerfile voice.h picofuse/snd.h
 */
typedef struct snd_voice_t snd_voice_t;

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

/**
 * @brief Add a wave to a mixer, stopped.
 * @ingroup SoundVoice
 * @param mixer The mixer.
 * @param wave The wave.
 * @param frequency Its frequency in Hz, above 0 and below half the rate; for
 * noise, how often its level changes, below the rate. Noise near the rate is
 * hiss, and lower down, rumbling and crunchy.
 * @param gain Its gain, from 0 to 1.
 * @return The voice, or NULL if an argument's wrong, or the mixer has
 * SND_MIXER_VOICES already.
 *
 * A square starts square: its duty is 0.5.
 */
snd_voice_t *snd_voice_init_wave(snd_mixer_t *mixer, snd_wave_t wave,
                                 float frequency, float gain);

/**
 * @brief Add a sample to a mixer, stopped.
 * @ingroup SoundVoice
 * @param mixer The mixer.
 * @param sample The sample, copied, though its samples aren't.
 * @param gain Its gain, from 0 to 1.
 * @return The voice, at its root frequency, or as recorded without one; or
 * NULL if an argument's wrong, it would play more than 65535 times faster
 * than recorded, or the mixer has SND_MIXER_VOICES already.
 *
 * Started, it plays from its start, converted to the mixer's rate. Once it's
 * played through, it stops, unless it loops: then it plays on from loop_start
 * until it's stopped.
 */
snd_voice_t *snd_voice_init_sample(snd_mixer_t *mixer,
                                   const snd_sample_t *sample, float gain);

/**
 * @brief Add a stream to a mixer, stopped.
 * @ingroup SoundVoice
 * @param mixer The mixer.
 * @param stream The stream, which only this voice can play: it stays put
 * until the voice has been deinitialized and has finished releasing (see
 * snd_stream_deinit()).
 * @param gain Its gain, from 0 to 1.
 * @return The voice, or NULL if an argument's wrong, another voice has the
 * stream, it would play more than 65535 times faster than its rate, or the
 * mixer has SND_MIXER_VOICES already.
 *
 * Started, it plays the stream's frames as they're written, converted to the
 * mixer's rate: a stereo stream's left and right to the mixer's, with its pan
 * as their balance, or mixed together for a mono mixer. Stopped, it goes on
 * taking them while it releases. With none written yet, it plays silence;
 * once the stream's ended and it's played every frame, it stops. It can't be
 * set to another frequency.
 */
snd_voice_t *snd_voice_init_stream(snd_mixer_t *mixer, snd_stream_t *stream,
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

/**
 * @brief Remove a voice from its mixer, and wait until it's freed.
 * @ingroup SoundVoice
 * @param voice The voice, or NULL. Not to be used again.
 *
 * As snd_voice_deinit(), but once it returns, the mixer won't read the voice
 * again, so a sample's samples can be freed. A voice that's playing, or still
 * releasing, is released first, which needs the mixer to be filling, and
 * takes its envelope's release.
 */
void snd_voice_deinit_wait(snd_voice_t *voice);

///////////////////////////////////////////////////////////////////////////////
// PLAYING

/**
 * @brief Start playing a voice, from the mixer's next block.
 * @ingroup SoundVoice
 * @param voice The voice, or NULL.
 *
 * Started again, while it's playing or releasing, a wave's or a sample's
 * attack starts again, from its envelope's level; a sample that's still
 * sounding fades out over SND_MIXER_FADE_MS first, then plays from its start,
 * so that it doesn't click. A stream plays on. A stop and a start before the
 * mixer's next block start it again.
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

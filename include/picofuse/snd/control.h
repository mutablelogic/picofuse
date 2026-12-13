/**
 * @file control.h
 * @brief Sound control
 * @defgroup SoundControl Control
 * @ingroup Sound
 *
 * Changes a voice while it plays: its frequency, gain, pan and envelope, and
 * a square's duty,
 * from the mixer's next block. A change of gain or pan ramps over
 * SND_MIXER_FADE_MS, so that it doesn't click; a change of frequency keeps the
 * wave's phase. Values set while a voice is stopped are what it starts with.
 *
 * A voice's envelope shapes it. Started, it rises from where it is to full
 * over its attack, then falls over its decay to its sustain level, which it
 * holds until it's stopped. Then it falls to silence over its release. Each
 * stage is a straight line. Without an envelope, a voice fades in and out
 * over SND_MIXER_FADE_MS.
 *
 * @code
 * // A plucked note: quick to sound, then dying away
 * snd_voice_set_envelope(voice, &(snd_envelope_t){
 *     .attack_ms = 5, .decay_ms = 300, .sustain = 0.3f, .release_ms = 400});
 * snd_voice_start(voice);
 * @endcode
 */
#pragma once
#include "voice.h"
#include <stdbool.h>
#include <stdint.h>

///////////////////////////////////////////////////////////////////////////////
// CONSTANTS

/**
 * @def SND_ENVELOPE_MAX_MS
 * @ingroup SoundControl
 * @brief The longest an envelope's attack, decay or release can be, in
 * milliseconds.
 */
#ifndef SND_ENVELOPE_MAX_MS
#define SND_ENVELOPE_MAX_MS 60000u
#endif

///////////////////////////////////////////////////////////////////////////////
// TYPES

/**
 * @brief A voice's envelope.
 * @ingroup SoundControl
 * @headerfile control.h picofuse/snd.h
 */
typedef struct {
  uint32_t attack_ms;  ///< From silence to full, once started
  uint32_t decay_ms;   ///< From full to the sustain level
  float sustain;       ///< The level held while playing, from 0 to 1
  uint32_t release_ms; ///< From the sustain level to silence, once stopped
} snd_envelope_t;

///////////////////////////////////////////////////////////////////////////////
// VOICES

/**
 * @brief Change a voice's frequency, from the mixer's next block.
 * @ingroup SoundControl
 * @param voice The voice.
 * @param frequency Its frequency in Hz: for a wave, above 0 and below half the
 * rate, or for noise below the rate; for a sample, the frequency it plays as if its root frequency were
 * this, so at most 65535 times faster than recorded.
 * @return Whether it's changed: false if the voice is NULL or deinitialized,
 * the frequency's out of range, or it's a sample without a root frequency.
 */
bool snd_voice_set_frequency(snd_voice_t *voice, float frequency);

/**
 * @brief Change a voice's gain, ramping to it from the mixer's next block.
 * @ingroup SoundControl
 * @param voice The voice.
 * @param gain Its gain, from 0 to 1.
 * @return Whether it's changed: false if the voice is NULL or deinitialized,
 * or the gain's out of range.
 */
bool snd_voice_set_gain(snd_voice_t *voice, float gain);

/**
 * @brief Change a voice's pan, ramping to it from the mixer's next block.
 * @ingroup SoundControl
 * @param voice The voice.
 * @param pan From -1, left, through 0, both, to 1, right. It keeps the power
 * constant, so it's as loud wherever it's panned: centred, each channel's at
 * 0.707 of the voice's gain, and panned all the way, one's at the gain and
 * the other's silent. For a stereo stream it's a balance instead: the
 * channel it's panned away from is turned down, and the other's left at the
 * gain. A mono mixer ignores it. It's 0 when the voice is initialized.
 * @return Whether it's changed: false if the voice is NULL or deinitialized,
 * or the pan's out of range.
 */
bool snd_voice_set_pan(snd_voice_t *voice, float pan);

/**
 * @brief Change a voice's envelope, from the mixer's next block.
 * @ingroup SoundControl
 * @param voice The voice.
 * @param envelope The envelope, or NULL for the default: a fade in and out
 * over SND_MIXER_FADE_MS. Its times are at most SND_ENVELOPE_MAX_MS; 0 is at
 * once.
 * @return Whether it's changed: false if the voice is NULL or deinitialized,
 * or the envelope's out of range.
 *
 * A stage that's under way carries on at its new rate, and a sustain level
 * that's being held is ramped to.
 */
bool snd_voice_set_envelope(snd_voice_t *voice, const snd_envelope_t *envelope);

/**
 * @brief Change a square's duty, from the mixer's next block.
 * @ingroup SoundControl
 * @param voice The voice, a square.
 * @param duty The part of each turn it's high for, above 0 and below 1. At
 * 0.5 it's square; nearer 0 or 1, a narrow pulse, thinner and more nasal.
 * Swept while it plays, it shimmers.
 * @return Whether it's changed: false if the voice is NULL or deinitialized,
 * isn't a square, or the duty's out of range.
 */
bool snd_voice_set_duty(snd_voice_t *voice, float duty);

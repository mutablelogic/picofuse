/**
 * @file control.h
 * @brief Sound control
 * @defgroup SoundControl Control
 * @ingroup Sound
 *
 * Changes a voice while it plays: its frequency, gain and pan, from the
 * mixer's next block. A change of gain or pan ramps as fast as a voice fades,
 * so that it doesn't click; a change of frequency keeps the wave's phase.
 * Values set while a voice is stopped are what it starts with.
 */
#pragma once
#include "voice.h"
#include <stdbool.h>

///////////////////////////////////////////////////////////////////////////////
// VOICES

/**
 * @brief Change a voice's frequency, from the mixer's next block.
 * @ingroup SoundControl
 * @param voice The voice.
 * @param frequency Its frequency in Hz, above 0 and below half the rate.
 * @return Whether it's changed: false if the voice is NULL or deinitialized,
 * or the frequency's out of range.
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
 * @param pan From -1, left, through 0, both, to 1, right: the channel it's
 * panned away from is turned down, and the other stays at the voice's gain.
 * A mono mixer ignores it. It's 0 when the voice is initialized.
 * @return Whether it's changed: false if the voice is NULL or deinitialized,
 * or the pan's out of range.
 */
bool snd_voice_set_pan(snd_voice_t *voice, float pan);

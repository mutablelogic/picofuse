/**
 * @file snd.h
 * @brief Sound library.
 * @defgroup Sound Sound
 * @ingroup Picofuse
 *
 * The Sound module plays audio: 16-bit samples, mono or stereo, which a
 * callback fills as they're needed. On a Pico, out through I2S (hw_i2s); on a
 * Mac or Linux, through SDL3's default playback device. MP3s are decoded
 * into frames, which a stream carries to a voice to play.
 */
#pragma once
#include "snd/output.h"
#include "snd/mixer.h"
#include "snd/stream.h"
#include "snd/voice.h"
#include "snd/control.h"
#include "snd/mp3.h"
#include "snd/player.h"

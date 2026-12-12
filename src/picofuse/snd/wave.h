#pragma once
#include <picofuse/snd.h>
#include <stdbool.h>
#include <stdint.h>

// A wave's state, as a voice plays it: integers only, as it runs from an
// interrupt on an RP2040, which has no FPU
typedef struct {
  uint8_t shape;  // snd_wave_t
  uint32_t phase; // a turn is 2^32
  uint32_t step;  // phase a frame
  uint32_t duty;  // a square's: the part of a turn it's high for
  uint32_t seed;  // noise's: its random number generator
  int32_t held;   // noise's: its level, until the phase next turns
  bool turned;    // the phase has turned since: noise's next level is due
} _snd_wave_t;

// Sets up a wave, at phase 0. Its step and duty are set by the caller; seed
// varies the noise between voices
void _snd_wave_init(_snd_wave_t *wave, snd_wave_t shape, uint32_t seed);

// The wave's next frame, from -32768 to 32767 or a little past where it's
// smoothed, and turns its phase a step
int32_t _snd_wave_next(_snd_wave_t *wave);

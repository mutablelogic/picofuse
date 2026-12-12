#include "wave.h"

// Waves for voices, a frame at a time from a 32-bit phase.
//
// A sine's from a table. A square, saw or triangle has a sharp edge or corner
// each turn, whose harmonics go on past half the rate; sampled as they are,
// they'd fold back down as tones out of tune with the note. So the frames
// either side of each are smoothed: a jump with a two-frame polynomial
// (PolyBLEP), and a corner with its integral (PolyBLAMP), after Välimäki,
// Pekonen and Nam, "Perceptually informed synthesis of bandlimited classical
// waveforms using integrated polynomial interpolation", JASA 131(1), 2012.
//
// Levels are in 32768ths. A distance from an edge is in frames, also in
// 32768ths: under a frame from it is smoothed, and 64-bit division's only
// needed there.

///////////////////////////////////////////////////////////////////////////////
// GLOBALS

// A turn of a sine, 32767 at its peak, with the first repeated at the end to
// interpolate up to it
static const int16_t _snd_wave_sine[257] = {
    0,      804,    1608,   2410,   3212,   4011,   4808,   5602,   6393,
    7179,   7962,   8739,   9512,   10278,  11039,  11793,  12539,  13279,
    14010,  14732,  15446,  16151,  16846,  17530,  18204,  18868,  19519,
    20159,  20787,  21403,  22005,  22594,  23170,  23731,  24279,  24811,
    25329,  25832,  26319,  26790,  27245,  27683,  28105,  28510,  28898,
    29268,  29621,  29956,  30273,  30571,  30852,  31113,  31356,  31580,
    31785,  31971,  32137,  32285,  32412,  32521,  32609,  32678,  32728,
    32757,  32767,  32757,  32728,  32678,  32609,  32521,  32412,  32285,
    32137,  31971,  31785,  31580,  31356,  31113,  30852,  30571,  30273,
    29956,  29621,  29268,  28898,  28510,  28105,  27683,  27245,  26790,
    26319,  25832,  25329,  24811,  24279,  23731,  23170,  22594,  22005,
    21403,  20787,  20159,  19519,  18868,  18204,  17530,  16846,  16151,
    15446,  14732,  14010,  13279,  12539,  11793,  11039,  10278,  9512,
    8739,   7962,   7179,   6393,   5602,   4808,   4011,   3212,   2410,
    1608,   804,    0,      -804,   -1608,  -2410,  -3212,  -4011,  -4808,
    -5602,  -6393,  -7179,  -7962,  -8739,  -9512,  -10278, -11039, -11793,
    -12539, -13279, -14010, -14732, -15446, -16151, -16846, -17530, -18204,
    -18868, -19519, -20159, -20787, -21403, -22005, -22594, -23170, -23731,
    -24279, -24811, -25329, -25832, -26319, -26790, -27245, -27683, -28105,
    -28510, -28898, -29268, -29621, -29956, -30273, -30571, -30852, -31113,
    -31356, -31580, -31785, -31971, -32137, -32285, -32412, -32521, -32609,
    -32678, -32728, -32757, -32767, -32757, -32728, -32678, -32609, -32521,
    -32412, -32285, -32137, -31971, -31785, -31580, -31356, -31113, -30852,
    -30571, -30273, -29956, -29621, -29268, -28898, -28510, -28105, -27683,
    -27245, -26790, -26319, -25832, -25329, -24811, -24279, -23731, -23170,
    -22594, -22005, -21403, -20787, -20159, -19519, -18868, -18204, -17530,
    -16846, -16151, -15446, -14732, -14010, -13279, -12539, -11793, -11039,
    -10278, -9512,  -8739,  -7962,  -7179,  -6393,  -5602,  -4808,  -4011,
    -3212,  -2410,  -1608,  -804,   0,
};

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

// How near the phase is to an edge at phase 0, under a frame away: 32768
// less the distance, so 32768 on it and 0 a frame away; 0 if it's further,
// or the wave doesn't move. Whether it's after the edge, or before it, is set
static inline int32_t _snd_wave_near(uint32_t phase, uint32_t step,
                                     bool *after) {
  uint32_t distance;
  if (phase < step) {
    distance = phase;
    *after = true;
  } else if ((uint32_t)(0u - phase) < step) {
    distance = 0u - phase;
    *after = false;
  } else {
    return 0;
  }
  return 32768 - (int32_t)(((uint64_t)distance << 15) / step);
}

// PolyBLEP: what smooths a jump up of 2, from -1 to 1, at phase 0
static inline int32_t _snd_wave_blep(uint32_t phase, uint32_t step) {
  bool after;
  int32_t near = _snd_wave_near(phase, step, &after);
  if (near == 0) {
    return 0;
  }
  int32_t square = (near * near) >> 15;
  return after ? -square : square;
}

// PolyBLAMP: what smooths a corner at phase 0 where the slope goes up by 8 a
// turn, from -4 to 4: its cube, by the slope's change a frame, a sixth
static inline int32_t _snd_wave_blamp(uint32_t phase, uint32_t step) {
  bool after;
  int32_t near = _snd_wave_near(phase, step, &after);
  if (near == 0) {
    return 0;
  }
  int64_t cube = ((int64_t)near * near * near) >> 30;
  return (int32_t)((cube * step) / (3ll << 30));
}

static inline int32_t _snd_wave_sine_next(uint32_t phase) {
  uint32_t index = phase >> 24;
  int32_t frac = (int32_t)((phase >> 8) & 0xFFFFu);
  int32_t a = _snd_wave_sine[index];
  return a + (((_snd_wave_sine[index + 1] - a) * frac) >> 16);
}

// High for duty of a turn, then low: a jump up at phase 0, down at duty
static inline int32_t _snd_wave_square_next(uint32_t phase, uint32_t step,
                                            uint32_t duty) {
  int32_t s = phase < duty ? 32767 : -32767;
  return s + _snd_wave_blep(phase, step) - _snd_wave_blep(phase - duty, step);
}

// Rising from -1 to 1 over a turn: a jump down at phase 0
static inline int32_t _snd_wave_saw_next(uint32_t phase, uint32_t step) {
  return (int32_t)(phase >> 16) - 32768 - _snd_wave_blep(phase, step);
}

// Rising from -1 to 1 over half a turn, then falling: a corner up at phase 0,
// down at half a turn
static inline int32_t _snd_wave_triangle_next(uint32_t phase, uint32_t step) {
  int32_t s = phase < 0x80000000u ? (int32_t)(phase >> 15) - 32768
                                  : 98304 - (int32_t)(phase >> 15);
  return s + _snd_wave_blamp(phase, step) -
         _snd_wave_blamp(phase - 0x80000000u, step);
}

// A random level, held until the phase turns: xorshift32
static inline int32_t _snd_wave_noise_next(_snd_wave_t *wave) {
  if (wave->turned) {
    wave->turned = false;
    uint32_t x = wave->seed;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    wave->seed = x;
    wave->held = (int32_t)(int16_t)(x >> 16);
  }
  return wave->held;
}

///////////////////////////////////////////////////////////////////////////////
// PUBLIC METHODS

void _snd_wave_init(_snd_wave_t *wave, snd_wave_t shape, uint32_t seed) {
  wave->shape = (uint8_t)shape;
  wave->phase = 0;
  wave->seed = seed != 0 ? seed : 1u; // xorshift's stuck at 0
  wave->held = 0;
  wave->turned = true; // a level from the first frame
}

int32_t _snd_wave_next(_snd_wave_t *wave) {
  uint32_t phase = wave->phase;
  uint32_t step = wave->step;
  int32_t s;
  switch (wave->shape) {
  case snd_wave_square:
    s = _snd_wave_square_next(phase, step, wave->duty);
    break;
  case snd_wave_saw:
    s = _snd_wave_saw_next(phase, step);
    break;
  case snd_wave_triangle:
    s = _snd_wave_triangle_next(phase, step);
    break;
  case snd_wave_noise:
    s = _snd_wave_noise_next(wave);
    break;
  default:
    s = _snd_wave_sine_next(phase);
    break;
  }
  wave->phase = phase + step;
  if (wave->phase < phase) {
    wave->turned = true;
  }
  return s;
}

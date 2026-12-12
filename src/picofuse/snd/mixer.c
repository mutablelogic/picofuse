#include "private.h"
#include <picofuse/sys.h>
#include <string.h>

// The mixer adds up its voices' samples into 32 bits a frame, a block at a
// time, then clips them to 16. It's all integers, as an RP2040 has no FPU and
// it runs from an interrupt there: floats are converted when a voice is
// initialized. Mixers and their voices come from a static pool; each mixer's
// block from the heap, as its size is the caller's.
//
// A voice fades in when it's started and out when it's stopped, so that it
// doesn't click: its level, which only the mixer changes, ramps between 0 and
// 1 over SND_MIXER_FADE_MS. A deinitialized voice is released, and freed
// when it's silent and the mixer can't be mixing it: by the mixer, or at once
// if the mixer isn't filling. So its slot isn't reused while it's being mixed.
// Its state and level are all that's shared with the mixer: its other fields
// are only written while it's silent.

///////////////////////////////////////////////////////////////////////////////
// TYPES

typedef enum {
  _snd_voice_free = 0,
  _snd_voice_claimed, // being initialized
  _snd_voice_stopped,
  _snd_voice_playing,
  _snd_voice_releasing, // deinitialized, fading out to be freed
} _snd_voice_state_t;

struct snd_voice_t {
  sys_atomic_t state;
  uint32_t phase;     // a turn is 2^32
  uint32_t step;      // phase a frame
  int32_t gain;       // 1 is 32768
  sys_atomic_t level; // the fade, 0 to 32768
  snd_mixer_t *mixer;
};

struct snd_mixer_t {
  sys_atomic_t used;
  int32_t *block; // frames x channels
  size_t frames;
  uint32_t rate;
  uint8_t channels;
  int32_t fade_step;    // level a frame
  sys_atomic_t filling; // snd_mixer_fill() is running
  snd_voice_t voices[SND_MIXER_VOICES];
};

///////////////////////////////////////////////////////////////////////////////
// GLOBALS

static snd_mixer_t _snd_mixer_pool[SND_MIXER_CAPACITY];

// A turn of a sine, 32767 at its peak, with the first repeated at the end to
// interpolate up to it
static const int16_t _snd_sine[257] = {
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

// Adds a sine to the block, its level ramping towards target: the table's top
// 8 bits of phase, interpolated by the next 16
static void _snd_voice_sine(snd_voice_t *voice, int32_t *block, size_t frames,
                            uint8_t channels, int32_t target,
                            int32_t fade_step) {
  uint32_t phase = voice->phase;
  int32_t level = (int32_t)sys_atomic_get(&voice->level);
  for (size_t i = 0; i < frames; i++) {
    if (level < target) {
      level = level + fade_step < target ? level + fade_step : target;
    } else if (level > target) {
      level = level - fade_step > target ? level - fade_step : target;
    }
    uint32_t index = phase >> 24;
    int32_t frac = (int32_t)((phase >> 8) & 0xFFFFu);
    int32_t a = _snd_sine[index];
    int32_t s = a + (((_snd_sine[index + 1] - a) * frac) >> 16);
    int32_t v = (((s * voice->gain) >> 15) * level) >> 15;
    for (uint8_t c = 0; c < channels; c++) {
      block[i * channels + c] += v;
    }
    phase += voice->step;
  }
  voice->phase = phase;
  sys_atomic_set(&voice->level, (uint32_t)level);
}

///////////////////////////////////////////////////////////////////////////////
// MIXER

snd_mixer_t *snd_mixer_init(const snd_config_t *config) {
  uint8_t channels;
  size_t frames;
  if (!_snd_config(config, &channels, &frames) ||
      frames > SIZE_MAX / sizeof(int32_t) / channels) {
    return NULL;
  }
  snd_mixer_t *mixer = NULL;
  for (size_t i = 0; i < SND_MIXER_CAPACITY; i++) {
    uint32_t expected = 0;
    if (sys_atomic_compare_swap(&_snd_mixer_pool[i].used, &expected, 1)) {
      mixer = &_snd_mixer_pool[i];
      break;
    }
  }
  if (mixer == NULL) {
    return NULL;
  }
  mixer->block = sys_calloc(frames * channels, sizeof(int32_t));
  if (mixer->block == NULL) {
    sys_atomic_set(&mixer->used, 0);
    return NULL;
  }
  mixer->frames = frames;
  mixer->rate = config->rate;
  mixer->channels = channels;
  uint32_t fade = config->rate * SND_MIXER_FADE_MS / 1000u;
  mixer->fade_step = fade > 0 && fade < 32768u ? (int32_t)(32768u / fade) : 1;
  if (fade == 0) {
    mixer->fade_step = 32768;
  }
  for (size_t i = 0; i < SND_MIXER_VOICES; i++) {
    sys_atomic_set(&mixer->voices[i].state, _snd_voice_free);
  }
  return mixer;
}

void snd_mixer_deinit(snd_mixer_t *mixer) {
  if (mixer == NULL || mixer->block == NULL) {
    return;
  }
  sys_free(mixer->block);
  mixer->block = NULL;
  sys_atomic_set(&mixer->used, 0);
}

void snd_mixer_fill(snd_output_t *output, int16_t *samples, size_t frames,
                    void *userdata) {
  (void)output;
  snd_mixer_t *mixer = userdata;
  if (mixer == NULL || samples == NULL || mixer->block == NULL) {
    return;
  }
  uint8_t channels = mixer->channels;

  // Before any voice's state is read: see snd_voice_deinit()
  sys_atomic_set(&mixer->filling, 1);
  __atomic_thread_fence(__ATOMIC_SEQ_CST);

  // A block at a time, if the output asks for more
  while (frames > 0) {
    size_t n = frames < mixer->frames ? frames : mixer->frames;
    memset(mixer->block, 0, n * channels * sizeof(int32_t));
    for (size_t i = 0; i < SND_MIXER_VOICES; i++) {
      snd_voice_t *voice = &mixer->voices[i];
      uint32_t state = sys_atomic_get(&voice->state);
      bool playing = state == _snd_voice_playing;
      if (state < _snd_voice_stopped) {
        continue;
      }
      if (playing || sys_atomic_get(&voice->level) > 0) {
        _snd_voice_sine(voice, mixer->block, n, channels, playing ? 32768 : 0,
                        mixer->fade_step);
      }

      // Silent, once deinitialized: free
      uint32_t expected = _snd_voice_releasing;
      if (state == _snd_voice_releasing && sys_atomic_get(&voice->level) == 0) {
        sys_atomic_compare_swap(&voice->state, &expected, _snd_voice_free);
      }
    }
    for (size_t i = 0; i < n * channels; i++) {
      int32_t v = mixer->block[i];
      samples[i] = (int16_t)(v > INT16_MAX ? INT16_MAX
                                           : (v < INT16_MIN ? INT16_MIN : v));
    }
    samples += n * channels;
    frames -= n;
  }
  sys_atomic_set(&mixer->filling, 0);
}

///////////////////////////////////////////////////////////////////////////////
// VOICES

snd_voice_t *snd_voice_init_sine(snd_mixer_t *mixer, float frequency,
                                 float gain) {
  // Written so that NaN's refused too
  if (mixer == NULL || mixer->block == NULL || !(frequency > 0.0f) ||
      !(frequency < (float)mixer->rate / 2.0f) || !(gain >= 0.0f) ||
      !(gain <= 1.0f)) {
    return NULL;
  }
  for (size_t i = 0; i < SND_MIXER_VOICES; i++) {
    snd_voice_t *voice = &mixer->voices[i];
    uint32_t expected = _snd_voice_free;
    if (!sys_atomic_compare_swap(&voice->state, &expected,
                                 _snd_voice_claimed)) {
      continue;
    }
    voice->mixer = mixer;
    voice->phase = 0;
    voice->step =
        (uint32_t)((double)frequency * 4294967296.0 / (double)mixer->rate);
    voice->gain = (int32_t)(gain * 32768.0f);
    sys_atomic_set(&voice->level, 0);
    sys_atomic_set(&voice->state, _snd_voice_stopped);
    return voice;
  }
  return NULL;
}

void snd_voice_deinit(snd_voice_t *voice) {
  if (voice == NULL) {
    return;
  }
  uint32_t expected = _snd_voice_playing;
  if (!sys_atomic_compare_swap(&voice->state, &expected,
                               _snd_voice_releasing)) {
    expected = _snd_voice_stopped;
    if (!sys_atomic_compare_swap(&voice->state, &expected,
                                 _snd_voice_releasing)) {
      return;
    }
  }

  // Silent, and not being mixed: free now. A fill that starts from here
  // sees it released and silent, so leaves it alone, or frees it itself.
  // Otherwise the mixer frees it once it's faded out
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  if (sys_atomic_get(&voice->mixer->filling) == 0 &&
      sys_atomic_get(&voice->level) == 0) {
    expected = _snd_voice_releasing;
    sys_atomic_compare_swap(&voice->state, &expected, _snd_voice_free);
  }
}

void snd_voice_start(snd_voice_t *voice) {
  uint32_t expected = _snd_voice_stopped;
  if (voice != NULL) {
    sys_atomic_compare_swap(&voice->state, &expected, _snd_voice_playing);
  }
}

void snd_voice_stop(snd_voice_t *voice) {
  uint32_t expected = _snd_voice_playing;
  if (voice != NULL) {
    sys_atomic_compare_swap(&voice->state, &expected, _snd_voice_stopped);
  }
}

bool snd_voice_playing(const snd_voice_t *voice) {
  if (voice == NULL) {
    return false;
  }
  uint32_t state = sys_atomic_get(&voice->state);
  return state == _snd_voice_playing ||
         (state == _snd_voice_stopped && sys_atomic_get(&voice->level) > 0);
}

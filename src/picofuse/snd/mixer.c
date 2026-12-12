#include "private.h"
#include <picofuse/sys.h>
#include <string.h>

// The mixer adds up its voices' samples into 32 bits a frame, a block at a
// time, then clips them to 16. It's all integers, as an RP2040 has no FPU and
// it runs from an interrupt there: floats are converted when a voice is
// initialized. Mixers and their voices come from a static pool; each mixer's
// block from the heap, as its size is the caller's.
//
// A voice's source is a sine, from a table, or a sample in memory, read at a
// step a frame and interpolated between its frames. Started, a sample plays
// from its start; once it's played through, unless it loops, it stops.
//
// A voice's envelope shapes it: started, it rises over its attack to full,
// then falls over its decay to its sustain level, which it holds until it's
// stopped, then falls to silence over its release. Its envelope runs in
// 2^30ths, so that long stages still change smoothly. Without one set, it
// fades in and out over SND_MIXER_FADE_MS, so that it doesn't click. Each
// channel's level, its gain and pan, ramps to a change at full scale over
// SND_MIXER_FADE_MS too.
//
// Its frequency, gain, pan and envelope are changed through its pending
// values, which the mixer takes at the start of each block: a sequence count,
// odd while they're being written, makes sure it takes them whole.
//
// A deinitialized voice is released, and freed when it's silent and the mixer
// can't be mixing it: by the mixer, or at once if the mixer isn't filling. So
// its slot isn't reused while it's being mixed. Its state, level and pending
// values are all that's shared between the mixer and the caller: its other
// fields are one or the other's, or written only while it's claimed.

///////////////////////////////////////////////////////////////////////////////
// TYPES

typedef enum {
  _snd_voice_free = 0,
  _snd_voice_claimed, // being initialized
  _snd_voice_stopped,
  _snd_voice_playing,
  _snd_voice_releasing, // deinitialized, fading out to be freed
} _snd_voice_state_t;

typedef enum {
  _snd_voice_sine = 0,
  _snd_voice_sample,
} _snd_voice_kind_t;

typedef enum {
  _snd_envelope_idle = 0, // silent
  _snd_envelope_attack,
  _snd_envelope_decay,
  _snd_envelope_sustain,
  _snd_envelope_release,
} _snd_envelope_stage_t;

// Full scale for an envelope
#define _SND_ENVELOPE_FULL (1u << 30)

// An envelope, as the mixer runs it: each stage's change a frame, and the
// sustain level, in 2^30ths
typedef struct {
  uint32_t attack;
  uint32_t decay;
  uint32_t sustain;
  uint32_t release;
} _snd_envelope_steps_t;

struct snd_voice_t {
  sys_atomic_t state;
  snd_mixer_t *mixer;
  uint8_t kind;
  snd_sample_t sample; // for a sample

  // The mixer's: 1 is 32768
  uint32_t phase;     // a sine's: a turn is 2^32
  uint64_t position;  // a sample's: a frame is 2^16
  uint32_t step;      // phase or position a frame
  int32_t target[2];  // each channel's level: its gain and pan
  int32_t current[2]; // and now
  _snd_envelope_steps_t envelope;
  uint32_t env; // the envelope now, 0 to _SND_ENVELOPE_FULL
  uint8_t stage;
  sys_atomic_t level; // above 0 unless the envelope's idle

  // Pending, for the mixer to take
  sys_atomic_t seq; // odd while they're being written
  sys_atomic_t pending_step;
  sys_atomic_t pending_target[2];
  sys_atomic_t pending_envelope[4]; // attack, decay, sustain, release

  // The caller's, from which the pending values are worked out
  float frequency;
  float gain;
  float pan;
  snd_envelope_t shape;
};

struct snd_mixer_t {
  sys_atomic_t used;
  int32_t *block; // frames x channels
  size_t frames;
  uint32_t rate;
  uint8_t channels;
  int32_t fade_step;    // a channel's level a frame, ramping to a change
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

// Takes the voice's pending values, unless they're being written
static void _snd_voice_take(snd_voice_t *voice) {
  uint32_t seq = sys_atomic_get(&voice->seq);
  if (seq & 1u) {
    return;
  }
  uint32_t step = sys_atomic_get(&voice->pending_step);
  uint32_t left = sys_atomic_get(&voice->pending_target[0]);
  uint32_t right = sys_atomic_get(&voice->pending_target[1]);
  _snd_envelope_steps_t envelope = {
      sys_atomic_get(&voice->pending_envelope[0]),
      sys_atomic_get(&voice->pending_envelope[1]),
      sys_atomic_get(&voice->pending_envelope[2]),
      sys_atomic_get(&voice->pending_envelope[3]),
  };
  if (sys_atomic_get(&voice->seq) != seq) {
    return;
  }
  voice->step = step;
  voice->target[0] = (int32_t)left;
  voice->target[1] = (int32_t)right;
  voice->envelope = envelope;
}

// The envelope's next frame
static uint32_t _snd_envelope_next(snd_voice_t *voice, uint32_t env,
                                   uint32_t smooth) {
  const _snd_envelope_steps_t *e = &voice->envelope;
  switch (voice->stage) {
  case _snd_envelope_attack:
    env += e->attack;
    if (env >= _SND_ENVELOPE_FULL) {
      env = _SND_ENVELOPE_FULL;
      voice->stage = _snd_envelope_decay;
    }
    break;
  case _snd_envelope_decay:
    // A sustain raised above it is ramped to, in the sustain
    if (env > e->sustain && env - e->sustain > e->decay) {
      env -= e->decay;
    } else {
      if (env > e->sustain) {
        env = e->sustain;
      }
      voice->stage = _snd_envelope_sustain;
    }
    break;
  case _snd_envelope_sustain:
    // A changed sustain level's ramped to
    if (env > e->sustain) {
      env = env - e->sustain > smooth ? env - smooth : e->sustain;
    } else if (env < e->sustain) {
      env = e->sustain - env > smooth ? env + smooth : e->sustain;
    }
    break;
  case _snd_envelope_release:
    if (env > e->release) {
      env -= e->release;
    } else {
      env = 0;
      voice->stage = _snd_envelope_idle;
    }
    break;
  default:
    break;
  }
  return env;
}

// A sine's next sample: the table's top 8 bits of phase, interpolated by the
// next 16
static inline int32_t _snd_voice_next_sine(snd_voice_t *voice) {
  uint32_t phase = voice->phase;
  uint32_t index = phase >> 24;
  int32_t frac = (int32_t)((phase >> 8) & 0xFFFFu);
  int32_t a = _snd_sine[index];
  voice->phase = phase + voice->step;
  return a + (((_snd_sine[index + 1] - a) * frac) >> 16);
}

// A sample's next sample, interpolated between its frames, or false once
// it's played through. A loop goes back to its start, and interpolates
// across the join
static inline bool _snd_voice_next_sample(snd_voice_t *voice, int32_t *out) {
  const snd_sample_t *sample = &voice->sample;
  uint64_t position = voice->position;
  size_t index = (size_t)(position >> 16);
  if (index >= sample->length) {
    if (!sample->loop) {
      return false;
    }
    uint64_t start = (uint64_t)sample->loop_start << 16;
    uint64_t span = (uint64_t)(sample->length - sample->loop_start) << 16;
    position = start + (position - start) % span;
    index = (size_t)(position >> 16);
  }
  int32_t a = sample->samples[index];
  int32_t b = a;
  if (index + 1 < sample->length) {
    b = sample->samples[index + 1];
  } else if (sample->loop) {
    b = sample->samples[sample->loop_start];
  }
  int32_t frac = (int32_t)((position & 0xFFFFu) >> 1);
  voice->position = position + voice->step;
  *out = a + (((b - a) * frac) >> 15);
  return true;
}

// Adds a voice to the block, shaped by its envelope, each channel's level
// ramping to its target. False if it's a sample which has played through: it's
// silent from there
static bool _snd_voice_render(snd_voice_t *voice, int32_t *block, size_t frames,
                              uint8_t channels, bool playing,
                              int32_t fade_step) {
  // Silent, its levels are already where they're going
  if (voice->stage == _snd_envelope_idle) {
    voice->current[0] = voice->target[0];
    voice->current[1] = voice->target[1];
  }

  // Started, or stopped, from the start of the block
  if (playing && (voice->stage == _snd_envelope_idle ||
                  voice->stage == _snd_envelope_release)) {
    voice->stage = _snd_envelope_attack;
    voice->position = 0;
  } else if (!playing && voice->stage != _snd_envelope_idle &&
             voice->stage != _snd_envelope_release) {
    voice->stage = _snd_envelope_release;
  }

  uint32_t env = voice->env;
  bool sounding = true;
  uint32_t smooth = (uint32_t)fade_step << 15;
  int32_t level[2] = {voice->current[0], voice->current[1]};
  for (size_t i = 0; i < frames; i++) {
    int32_t s;
    if (voice->kind == _snd_voice_sine) {
      s = _snd_voice_next_sine(voice);
    } else if (!_snd_voice_next_sample(voice, &s)) {
      sounding = false;
      break;
    }
    env = _snd_envelope_next(voice, env, smooth);
    s = (s * (int32_t)(env >> 15)) >> 15;
    for (uint8_t c = 0; c < channels; c++) {
      int32_t target = voice->target[c];
      if (level[c] < target) {
        level[c] =
            level[c] + fade_step < target ? level[c] + fade_step : target;
      } else if (level[c] > target) {
        level[c] =
            level[c] - fade_step > target ? level[c] - fade_step : target;
      }
      block[i * channels + c] += (s * level[c]) >> 15;
    }
  }
  // A one-shot that's played through on the block's last frame
  if (sounding && voice->kind == _snd_voice_sample && !voice->sample.loop &&
      (voice->position >> 16) >= voice->sample.length) {
    sounding = false;
  }
  if (!sounding) {
    env = 0;
    voice->stage = _snd_envelope_idle;
  }
  voice->env = env;
  voice->current[0] = level[0];
  voice->current[1] = level[1];
  sys_atomic_set(&voice->level,
                 voice->stage == _snd_envelope_idle ? 0 : (env >> 15) | 1u);
  return sounding;
}

// Whether a gain and pan are in range: written so that NaN's refused too
static bool _snd_voice_valid(float gain, float pan) {
  return gain >= 0.0f && gain <= 1.0f && pan >= -1.0f && pan <= 1.0f;
}

// The step a frame for a frequency: a sine's phase, or a sample's position,
// played at its root frequency as recorded. False if it's out of range. A
// sample without a root frequency plays as recorded, at frequency 0, only
static bool _snd_voice_step(const snd_mixer_t *mixer, uint8_t kind,
                            const snd_sample_t *sample, float frequency,
                            uint32_t *step) {
  if (kind == _snd_voice_sine) {
    if (!(frequency > 0.0f) || !(frequency < (float)mixer->rate / 2.0f)) {
      return false;
    }
    *step = (uint32_t)((double)frequency * 4294967296.0 / (double)mixer->rate);
    return true;
  }
  double speed = (double)sample->rate / (double)mixer->rate;
  if (sample->root > 0.0f) {
    if (!(frequency > 0.0f)) {
      return false;
    }
    speed *= (double)frequency / (double)sample->root;
  } else if (frequency != 0.0f) {
    return false;
  }
  double position = speed * 65536.0;
  if (!(position >= 1.0) || !(position < 4294967296.0)) {
    return false;
  }
  *step = (uint32_t)position;
  return true;
}

// Whether an envelope's in range
static bool _snd_envelope_valid(const snd_envelope_t *shape) {
  return shape->attack_ms <= SND_ENVELOPE_MAX_MS &&
         shape->decay_ms <= SND_ENVELOPE_MAX_MS &&
         shape->release_ms <= SND_ENVELOPE_MAX_MS && shape->sustain >= 0.0f &&
         shape->sustain <= 1.0f;
}

// The change a frame which covers range in ms, or less: all at once for 0
static uint32_t _snd_envelope_step(uint32_t rate, uint32_t ms, uint32_t range) {
  uint64_t frames = (uint64_t)rate * ms / 1000u;
  if (frames == 0) {
    return _SND_ENVELOPE_FULL;
  }
  // Rounded up, so that it's over in time
  uint64_t step = (range + frames - 1u) / frames;
  return step > 0 ? (uint32_t)step : 1u;
}

// The default envelope: a fade in and out
static const snd_envelope_t _snd_envelope_default = {
    .attack_ms = SND_MIXER_FADE_MS,
    .decay_ms = 0,
    .sustain = 1.0f,
    .release_ms = SND_MIXER_FADE_MS,
};

// Sets the voice's pending values, from its frequency, gain, pan and envelope.
// Each channel's turned down by the pan away from it, and stays at the gain
// towards it; mono ignores it. The decay covers full scale down to the sustain
// level, and the release the sustain level (or full scale, without one) down
// to silence. One caller at a time: the sequence count's odd while they're
// written
static void _snd_voice_put(snd_voice_t *voice, float frequency, float gain,
                           float pan, const snd_envelope_t *shape) {
  const snd_mixer_t *mixer = voice->mixer;
  uint32_t seq = sys_atomic_get(&voice->seq);
  sys_atomic_set(&voice->seq, seq + 1u);
  __atomic_thread_fence(__ATOMIC_RELEASE);

  voice->frequency = frequency;
  voice->gain = gain;
  voice->pan = pan;
  voice->shape = *shape;
  float left = gain, right = gain;
  if (mixer->channels == 2) {
    left *= pan > 0.0f ? 1.0f - pan : 1.0f;
    right *= pan < 0.0f ? 1.0f + pan : 1.0f;
  }
  uint32_t step = 0;
  _snd_voice_step(mixer, voice->kind, &voice->sample, frequency, &step);
  sys_atomic_set(&voice->pending_step, step);
  sys_atomic_set(&voice->pending_target[0], (uint32_t)(left * 32768.0f));
  sys_atomic_set(&voice->pending_target[1], (uint32_t)(right * 32768.0f));

  uint32_t sustain = (uint32_t)(shape->sustain * (float)_SND_ENVELOPE_FULL);
  sustain = sustain > _SND_ENVELOPE_FULL ? _SND_ENVELOPE_FULL : sustain;
  sys_atomic_set(
      &voice->pending_envelope[0],
      _snd_envelope_step(mixer->rate, shape->attack_ms, _SND_ENVELOPE_FULL));
  sys_atomic_set(&voice->pending_envelope[1],
                 _snd_envelope_step(mixer->rate, shape->decay_ms,
                                    _SND_ENVELOPE_FULL - sustain));
  sys_atomic_set(&voice->pending_envelope[2], sustain);
  sys_atomic_set(
      &voice->pending_envelope[3],
      _snd_envelope_step(mixer->rate, shape->release_ms,
                         sustain > 0 ? sustain : _SND_ENVELOPE_FULL));
  sys_atomic_set(&voice->seq, seq + 2u);
}

// Whether the caller can change the voice: neither it nor its mixer's been
// deinitialized, which frees its voices
static bool _snd_voice_alive(const snd_voice_t *voice) {
  uint32_t state = sys_atomic_get(&voice->state);
  return state == _snd_voice_stopped || state == _snd_voice_playing;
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
  for (size_t i = 0; i < SND_MIXER_VOICES; i++) {
    sys_atomic_set(&mixer->voices[i].state, _snd_voice_free);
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
        _snd_voice_take(voice);
        if (!_snd_voice_render(voice, mixer->block, n, channels, playing,
                               mixer->fade_step)) {
          // Played through: stopped, unless it's been deinitialized
          uint32_t was = _snd_voice_playing;
          sys_atomic_compare_swap(&voice->state, &was, _snd_voice_stopped);
        }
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

// Claims a voice in the mixer, and sets it up: NULL if there's none free
static snd_voice_t *_snd_voice_init(snd_mixer_t *mixer, uint8_t kind,
                                    const snd_sample_t *sample, float frequency,
                                    float gain) {
  for (size_t i = 0; i < SND_MIXER_VOICES; i++) {
    snd_voice_t *voice = &mixer->voices[i];
    uint32_t expected = _snd_voice_free;
    if (!sys_atomic_compare_swap(&voice->state, &expected,
                                 _snd_voice_claimed)) {
      continue;
    }

    // Not mixed while it's claimed: what's pending's taken from its first
    // block
    voice->mixer = mixer;
    voice->kind = kind;
    if (sample != NULL) {
      voice->sample = *sample;
    }
    voice->phase = 0;
    voice->position = 0;
    voice->current[0] = voice->current[1] = 0;
    voice->target[0] = voice->target[1] = 0;
    voice->env = 0;
    voice->stage = _snd_envelope_idle;
    sys_atomic_set(&voice->level, 0);
    _snd_voice_put(voice, frequency, gain, 0.0f, &_snd_envelope_default);
    sys_atomic_set(&voice->state, _snd_voice_stopped);
    return voice;
  }
  return NULL;
}

snd_voice_t *snd_voice_init_sine(snd_mixer_t *mixer, float frequency,
                                 float gain) {
  uint32_t step;
  if (mixer == NULL || mixer->block == NULL || !_snd_voice_valid(gain, 0.0f) ||
      !_snd_voice_step(mixer, _snd_voice_sine, NULL, frequency, &step)) {
    return NULL;
  }
  return _snd_voice_init(mixer, _snd_voice_sine, NULL, frequency, gain);
}

snd_voice_t *snd_voice_init_sample(snd_mixer_t *mixer,
                                   const snd_sample_t *sample, float gain) {
  if (mixer == NULL || mixer->block == NULL || sample == NULL ||
      sample->samples == NULL || sample->length == 0 || sample->rate == 0 ||
      !(sample->root >= 0.0f) ||
      (sample->loop && sample->loop_start >= sample->length) ||
      !_snd_voice_valid(gain, 0.0f)) {
    return NULL;
  }
  float frequency = sample->root;
  uint32_t step;
  if (!_snd_voice_step(mixer, _snd_voice_sample, sample, frequency, &step)) {
    return NULL;
  }
  return _snd_voice_init(mixer, _snd_voice_sample, sample, frequency, gain);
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

bool snd_voice_set_frequency(snd_voice_t *voice, float frequency) {
  uint32_t step;
  // A sample without a root frequency only plays as recorded
  if (voice == NULL || !_snd_voice_alive(voice) ||
      (voice->kind == _snd_voice_sample && voice->sample.root == 0.0f) ||
      !_snd_voice_step(voice->mixer, voice->kind, &voice->sample, frequency,
                       &step)) {
    return false;
  }
  _snd_voice_put(voice, frequency, voice->gain, voice->pan, &voice->shape);
  return true;
}

bool snd_voice_set_gain(snd_voice_t *voice, float gain) {
  if (voice == NULL || !_snd_voice_alive(voice) ||
      !_snd_voice_valid(gain, voice->pan)) {
    return false;
  }
  _snd_voice_put(voice, voice->frequency, gain, voice->pan, &voice->shape);
  return true;
}

bool snd_voice_set_pan(snd_voice_t *voice, float pan) {
  if (voice == NULL || !_snd_voice_alive(voice) ||
      !_snd_voice_valid(voice->gain, pan)) {
    return false;
  }
  _snd_voice_put(voice, voice->frequency, voice->gain, pan, &voice->shape);
  return true;
}

bool snd_voice_set_envelope(snd_voice_t *voice,
                            const snd_envelope_t *envelope) {
  if (envelope == NULL) {
    envelope = &_snd_envelope_default;
  }
  if (voice == NULL || !_snd_voice_alive(voice) ||
      !_snd_envelope_valid(envelope)) {
    return false;
  }
  _snd_voice_put(voice, voice->frequency, voice->gain, voice->pan, envelope);
  return true;
}

bool snd_voice_playing(const snd_voice_t *voice) {
  if (voice == NULL) {
    return false;
  }
  uint32_t state = sys_atomic_get(&voice->state);
  return state == _snd_voice_playing ||
         (state == _snd_voice_stopped && sys_atomic_get(&voice->level) > 0);
}

#include "private.h"
#include "wave.h"
#include <math.h>
#include <picofuse/sys.h>
#include <string.h>

// The mixer adds up its voices' samples into 32 bits a frame, a block at a
// time, then bends them into 16: linear up to a knee at 7/8 of full scale,
// then curving towards full scale, which it never reaches, so loud peaks
// don't clip hard. Its gain scales each voice's level, once a block, so it's
// ramped to as a voice's gain is. It's all integers, as an RP2040 has no FPU and
// it runs from an interrupt there: floats are converted when a voice is
// initialized. Mixers and their voices come from a static pool; each mixer's
// block from the heap, as its size is the caller's.
//
// A voice's source is a wave (see wave.c), a sample in memory, or a stream
// (see stream.c): a sample's or a stream's frames are read at a step a frame,
// and interpolated between. Started, a sample plays from its start; once it's
// played through, unless it loops, it stops. A stream plays on from where it
// is, silence while it's empty, until it's ended and played through. A stream
// can be stereo, so a voice makes a sample for each channel.
//
// A voice's envelope shapes it: started, it rises over its attack to full,
// then falls over its decay to its sustain level, which it holds until it's
// stopped, then falls to silence over its release. Its envelope runs in
// 2^30ths, so that long stages still change smoothly. Without one set, it
// fades in and out over SND_MIXER_FADE_MS, so that it doesn't click. Each
// channel's level, its gain and pan, ramps to a change at full scale over
// SND_MIXER_FADE_MS too.
//
// Started again, as each snd_voice_start() is counted, its attack starts
// again from where its envelope is. A sample that's still sounding fades out
// over SND_MIXER_FADE_MS first, then plays from its start; a stream plays on.
//
// Its frequency, gain, pan and envelope are changed through its pending
// values, which the mixer takes at the start of each block: a sequence count,
// odd while they're being written, makes sure it takes them whole.
//
// A deinitialized voice is released, and freed when it's silent and the mixer
// can't be mixing it: by the mixer, or at once if the mixer isn't filling. So
// its slot isn't reused while it's being mixed; and a stream's let go then,
// for it to be freed. Its state, level and pending
// values are all that's shared between the mixer and the caller: its other
// fields are one or the other's, or written only while it's claimed.

///////////////////////////////////////////////////////////////////////////////
// TYPES

typedef enum {
  _snd_voice_free = 0,
  _snd_voice_claimed, // being initialized, or freed
  _snd_voice_stopped,
  _snd_voice_playing,
  _snd_voice_releasing, // deinitialized, fading out to be freed
} _snd_voice_state_t;

// A voice's state word: its state in the low bits, and above them, how many
// times it's been started, so that a change to either fails a swap from
// what was read
#define _SND_VOICE_STATE(word) ((word) & 7u)
#define _SND_VOICE_STARTS(word) ((word) >> 3)
#define _SND_VOICE_WITH(word, state) (((word) & ~7u) | (uint32_t)(state))

typedef enum {
  _snd_voice_wave = 0,
  _snd_voice_sample,
  _snd_voice_stream,
} _snd_voice_kind_t;

typedef enum {
  _snd_envelope_idle = 0, // silent
  _snd_envelope_attack,
  _snd_envelope_decay,
  _snd_envelope_sustain,
  _snd_envelope_release,
  _snd_envelope_restart, // a sample fading out, to start again from its start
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
  sys_atomic_t *freed; // set once it's freed, for snd_voice_deinit_wait(), or NULL
  snd_mixer_t *mixer;
  uint8_t kind;
  snd_sample_t sample;  // for a sample, or a stream's rate
  snd_stream_t *stream; // for a stream

  // The mixer's: 1 is 32768
  _snd_wave_t wave;   // a wave's, its step and duty taken from pending
  uint64_t position;  // a sample's: a frame is 2^16; a stream's, within one
  uint32_t step;      // a sample's position a frame
  int32_t target[2];  // each channel's level: its gain and pan
  int32_t current[2]; // and now
  _snd_envelope_steps_t envelope;
  uint32_t env; // the envelope now, 0 to _SND_ENVELOPE_FULL
  uint8_t stage;
  uint32_t started;   // starts, as last acted on
  sys_atomic_t level; // above 0 unless the envelope's idle

  // Pending, for the mixer to take
  sys_atomic_t seq; // odd while they're being written
  sys_atomic_t pending_step;
  sys_atomic_t pending_duty;
  sys_atomic_t pending_target[2];
  sys_atomic_t pending_envelope[4]; // attack, decay, sustain, release

  // The caller's, from which the pending values are worked out
  float frequency;
  float gain;
  float pan;
  float duty;
  snd_envelope_t shape;
};

struct snd_mixer_t {
  sys_atomic_t used;
  int32_t *block; // frames x channels
  size_t frames;
  uint32_t rate;
  uint8_t channels;
  int32_t fade_step;    // a channel's level a frame, ramping to a change
  sys_atomic_t gain;    // its gain: 32768 is 1
  sys_atomic_t filling; // snd_mixer_fill() is running
  snd_voice_t voices[SND_MIXER_VOICES];
};

///////////////////////////////////////////////////////////////////////////////
// GLOBALS

static snd_mixer_t _snd_mixer_pool[SND_MIXER_CAPACITY];


///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

// Takes the voice's pending values, unless they're being written
static void _snd_voice_take(snd_voice_t *voice) {
  uint32_t seq = sys_atomic_get(&voice->seq);
  if (seq & 1u) {
    return;
  }
  uint32_t step = sys_atomic_get(&voice->pending_step);
  uint32_t duty = sys_atomic_get(&voice->pending_duty);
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
  voice->wave.step = step;
  voice->wave.duty = duty;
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
  case _snd_envelope_restart:
    // Faded out, it's started again from its start, from the next frame
    if (env > smooth) {
      env -= smooth;
    } else {
      env = 0;
      voice->stage = _snd_envelope_attack;
      voice->position = 0;
    }
    break;
  default:
    break;
  }
  return env;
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

// Where the mixer is in a stream, through a block
typedef struct {
  uint32_t head; // written, as last seen
  uint32_t tail; // taken
  bool empty;    // caught up, before its end
} _snd_cursor_t;

// Takes the whole frames a stream voice's position has moved past, those
// that are held
static inline uint32_t _snd_voice_skip_owed(snd_voice_t *voice,
                                            _snd_cursor_t *at) {
  uint32_t held = at->head - at->tail;
  uint64_t owed = voice->position >> 16;
  uint32_t taken = owed < held ? (uint32_t)owed : held;
  at->tail += taken;
  voice->position -= (uint64_t)taken << 16;
  return held - taken;
}

// A stream's next sample for each channel, interpolated between its frames:
// silence while it's empty, or false once it's ended and played through. A
// stereo stream's mixed together for a mono mixer. Whole frames its position
// moves past, beyond those held, are owed, and taken once they're written
static inline bool _snd_voice_next_stream(snd_voice_t *voice,
                                          _snd_cursor_t *at, uint8_t channels,
                                          int32_t s[2]) {
  const snd_stream_t *stream = voice->stream;
  uint32_t held = _snd_voice_skip_owed(voice, at);
  if (held == 0) {
    // Written since it was last looked at? Its end's read first, so that
    // frames written before it are seen
    bool ended = sys_atomic_get(&stream->ended) != 0;
    at->head = sys_atomic_get(&stream->head);
    held = _snd_voice_skip_owed(voice, at);
    if (held == 0) {
      if (ended) {
        return false;
      }
      at->empty = true;
      s[0] = s[1] = 0;
      return true;
    }
  }
  uint8_t sc = stream->channels;
  const int16_t *a = stream->frames + (at->tail & stream->mask) * sc;
  const int16_t *b =
      held > 1 ? stream->frames + ((at->tail + 1u) & stream->mask) * sc : a;
  int32_t frac = (int32_t)((voice->position & 0xFFFFu) >> 1);
  int32_t v[2];
  for (uint8_t c = 0; c < sc; c++) {
    v[c] = a[c] + (((b[c] - a[c]) * frac) >> 15);
  }
  if (sc == 1) {
    s[0] = s[1] = v[0];
  } else if (channels == 2) {
    s[0] = v[0];
    s[1] = v[1];
  } else {
    s[0] = (v[0] + v[1]) >> 1;
  }
  voice->position += voice->step;
  return true;
}

// Whether a stream's ended, and its every frame's been played
static inline bool _snd_voice_stream_done(snd_voice_t *voice,
                                          _snd_cursor_t *at) {
  const snd_stream_t *stream = voice->stream;
  bool ended = sys_atomic_get(&stream->ended) != 0;
  at->head = sys_atomic_get(&stream->head);
  return _snd_voice_skip_owed(voice, at) == 0 && ended;
}

// Drops what's been written to a voice's stream before a clear, if one's been
// asked for since the last
static void _snd_voice_skip(snd_voice_t *voice) {
  snd_stream_t *stream = voice->stream;
  uint32_t skips = sys_atomic_get(&stream->skips);
  if (skips != stream->skipped) {
    stream->skipped = skips;
    // Only on: a clear during the last block may be behind where it took
    // the tail, and a later clear's target may have been read already
    uint32_t to = sys_atomic_get(&stream->skip_to);
    uint32_t tail = sys_atomic_get(&stream->tail);
    if ((int32_t)(to - tail) > 0) {
      sys_atomic_set(&stream->tail, to);
      voice->position = 0;
    }
  }
}

// Adds a voice to the block, shaped by its envelope, each channel's level
// ramping to its target. False if it's a sample which has played through: it's
// silent from there
static bool _snd_voice_render(snd_voice_t *voice, int32_t *block, size_t frames,
                              uint8_t channels, bool playing, uint32_t starts,
                              int32_t fade_step, uint32_t gain) {
  // Its levels, with the mixer's gain: at most 65535, so that a sample,
  // which can be -32768 or 32768 at a wave's peak, times one fits in 32 bits
  int32_t targets[2];
  for (uint8_t c = 0; c < 2; c++) {
    uint32_t t = ((uint32_t)voice->target[c] * gain) >> 15;
    targets[c] = (int32_t)(t < 65535u ? t : 65535u);
  }
  // Silent, its levels are already where they're going
  if (voice->stage == _snd_envelope_idle) {
    voice->current[0] = targets[0];
    voice->current[1] = targets[1];
  }

  // Started, or started again, or stopped, from the start of the block. A
  // stream plays on from where it is, so starting it again changes nothing.
  // A sample that's still sounding fades out first, rather than jumping to
  // its start, which would click; a wave rises from where it is
  bool again = starts != voice->started && voice->kind != _snd_voice_stream;
  if (playing && (voice->stage == _snd_envelope_idle ||
                  voice->stage == _snd_envelope_release || again)) {
    voice->started = starts;
    if (voice->kind == _snd_voice_sample &&
        voice->stage != _snd_envelope_idle && voice->env > 0) {
      voice->stage = _snd_envelope_restart;
    } else if (voice->stage != _snd_envelope_restart) {
      voice->stage = _snd_envelope_attack;
      voice->position = 0;
    }
  } else if (!playing && voice->stage != _snd_envelope_idle &&
             voice->stage != _snd_envelope_release) {
    voice->stage = _snd_envelope_release;
  }

  uint32_t env = voice->env;
  bool sounding = true;
  uint32_t smooth = (uint32_t)fade_step << 15;
  int32_t level[2] = {voice->current[0], voice->current[1]};
  _snd_cursor_t at = {0};
  if (voice->kind == _snd_voice_stream) {
    at.head = sys_atomic_get(&voice->stream->head);
    at.tail = sys_atomic_get(&voice->stream->tail);
  }
  for (size_t i = 0; i < frames; i++) {
    int32_t s[2];
    // Faded out: a stream's frames are left for when it starts again
    if (voice->kind == _snd_voice_stream &&
        voice->stage == _snd_envelope_idle) {
      break;
    }
    if (voice->kind == _snd_voice_wave) {
      s[0] = s[1] = _snd_wave_next(&voice->wave);
    } else if (voice->kind == _snd_voice_sample) {
      if (!_snd_voice_next_sample(voice, &s[0])) {
        if (voice->stage != _snd_envelope_restart) {
          sounding = false;
          break;
        }
        // Played through while it faded out: started again now
        voice->stage = _snd_envelope_attack;
        voice->position = 0;
        env = 0;
        _snd_voice_next_sample(voice, &s[0]);
      }
      s[1] = s[0];
    } else if (!_snd_voice_next_stream(voice, &at, channels, s)) {
      sounding = false;
      break;
    }
    env = _snd_envelope_next(voice, env, smooth);
    int32_t e = (int32_t)(env >> 15);
    for (uint8_t c = 0; c < channels; c++) {
      int32_t target = targets[c];
      if (level[c] < target) {
        level[c] =
            level[c] + fade_step < target ? level[c] + fade_step : target;
      } else if (level[c] > target) {
        level[c] =
            level[c] - fade_step > target ? level[c] - fade_step : target;
      }
      block[i * channels + c] += (((s[c] * e) >> 15) * level[c]) >> 15;
    }
  }
  // A stream that's played through on the block's last frame
  if (sounding && voice->kind == _snd_voice_stream &&
      _snd_voice_stream_done(voice, &at)) {
    sounding = false;
  }
  // What's been taken, and whether it ran short
  if (voice->kind == _snd_voice_stream) {
    snd_stream_t *stream = voice->stream;
    sys_atomic_set(&stream->tail, at.tail);
    if (at.empty) {
      sys_atomic_set(&stream->underruns,
                     sys_atomic_get(&stream->underruns) + 1u);
    }
  }
  // A one-shot that's played through on the block's last frame
  if (sounding && voice->kind == _snd_voice_sample && !voice->sample.loop &&
      voice->stage != _snd_envelope_restart &&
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

// The knee, from which a sample's bent towards full scale, and how far above
// it full scale is
#define _SND_MIXER_KNEE 28672
#define _SND_MIXER_ROOM (INT16_MAX - _SND_MIXER_KNEE)

// A sample bent into 16 bits: as it is up to the knee, then over the knee
// by d, the knee plus d * room / (d + room), which rises as steeply as the
// line at the knee, and towards full scale, which it never reaches. As far
// over as 8 voices at twice their gain is at most 2^20, so it's capped at
// 2^19, where it's within a sample of full scale, for the product to fit
static inline int16_t _snd_mixer_bend(int32_t v) {
  int32_t a = v < 0 ? -v : v;
  if (a <= _SND_MIXER_KNEE) {
    return (int16_t)v;
  }
  int32_t d = a - _SND_MIXER_KNEE;
  d = d < (1 << 19) ? d : (1 << 19);
  a = _SND_MIXER_KNEE + d * _SND_MIXER_ROOM / (d + _SND_MIXER_ROOM);
  return (int16_t)(v < 0 ? -a : a);
}

// Frees a released voice, unless it's been freed already, and lets go of its
// stream. It's claimed first, so that it's not taken again until it's let go
static void _snd_voice_reclaim(snd_voice_t *voice) {
  uint32_t expected = sys_atomic_get(&voice->state);
  if (_SND_VOICE_STATE(expected) != _snd_voice_releasing ||
      !sys_atomic_compare_swap(&voice->state, &expected, _snd_voice_claimed)) {
    return;
  }
  if (voice->kind == _snd_voice_stream) {
    sys_atomic_set(&voice->stream->voice, 0);
  }
  // Told once it's free, as its slot's someone else's from then
  sys_atomic_t *freed = voice->freed;
  voice->freed = NULL;
  sys_atomic_set(&voice->state, _snd_voice_free);
  if (freed != NULL) {
    sys_atomic_set(freed, 1);
  }
}

// Whether a gain and pan are in range: written so that NaN's refused too
static bool _snd_voice_valid(float gain, float pan) {
  return gain >= 0.0f && gain <= 1.0f && pan >= -1.0f && pan <= 1.0f;
}

// The step a frame for a frequency: a wave's phase, or a sample's position,
// played at its root frequency as recorded. False if it's out of range: a
// wave's below half the rate, except noise's, below the rate. A sample
// without a root frequency plays as recorded, at frequency 0, only
static bool _snd_voice_step(const snd_mixer_t *mixer, uint8_t kind,
                            uint8_t wave, const snd_sample_t *sample,
                            float frequency, uint32_t *step) {
  if (kind == _snd_voice_wave) {
    float limit = (float)mixer->rate / (wave == snd_wave_noise ? 1.0f : 2.0f);
    if (!(frequency > 0.0f) || !(frequency < limit)) {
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
  if (mixer->channels == 2 && voice->kind == _snd_voice_stream &&
      voice->stream->channels == 2) {
    // A stereo stream's balance: the channel it's panned away from turned
    // down, the other left as it is
    left *= pan > 0.0f ? 1.0f - pan : 1.0f;
    right *= pan < 0.0f ? 1.0f + pan : 1.0f;
  } else if (mixer->channels == 2) {
    // Constant power, so it's as loud wherever it's panned: each channel's
    // 0.707 of the gain when centred
    float theta = (pan + 1.0f) * 0.785398163f; // pi/4
    left = gain * cosf(theta);
    right = gain * sinf(theta);
    left = left > 0.0f ? left : 0.0f; // cos(pi/2) in a float is just under
    right = right > 0.0f ? right : 0.0f;
  }
  uint32_t step = 0;
  _snd_voice_step(mixer, voice->kind, voice->wave.shape, &voice->sample,
                  frequency, &step);
  sys_atomic_set(&voice->pending_step, step);
  sys_atomic_set(&voice->pending_duty,
                 (uint32_t)((double)voice->duty * 4294967296.0));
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
  uint32_t state = _SND_VOICE_STATE(sys_atomic_get(&voice->state));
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
  sys_atomic_set(&mixer->gain, 32768u);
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
    snd_voice_t *voice = &mixer->voices[i];
    if (_SND_VOICE_STATE(sys_atomic_get(&voice->state)) != _snd_voice_free &&
        voice->kind == _snd_voice_stream) {
      sys_atomic_set(&voice->stream->voice, 0);
    }
    sys_atomic_set(&voice->state, _snd_voice_free);
  }
  sys_free(mixer->block);
  mixer->block = NULL;
  sys_atomic_set(&mixer->used, 0);
}

void snd_mixer_fill(snd_output_t *output, int16_t *samples, size_t frames,
                    void *userdata) {
  snd_mixer_t *mixer = userdata;
  if (mixer == NULL || samples == NULL || mixer->block == NULL) {
    return;
  }
  uint8_t channels = mixer->channels;

  // Silence for an output with other channels: what's mixed wouldn't fit
  uint8_t wants = output != NULL ? snd_output_channels(output) : channels;
  if (wants != channels) {
    memset(samples, 0, frames * wants * sizeof(int16_t));
    return;
  }

  // Before any voice's state is read: see snd_voice_deinit()
  sys_atomic_set(&mixer->filling, 1);
  __atomic_thread_fence(__ATOMIC_SEQ_CST);

  // A block at a time, if the output asks for more
  while (frames > 0) {
    size_t n = frames < mixer->frames ? frames : mixer->frames;
    uint32_t gain = sys_atomic_get(&mixer->gain); // a block's

    memset(mixer->block, 0, n * channels * sizeof(int32_t));
    for (size_t i = 0; i < SND_MIXER_VOICES; i++) {
      snd_voice_t *voice = &mixer->voices[i];
      uint32_t word = sys_atomic_get(&voice->state);
      uint32_t state = _SND_VOICE_STATE(word);
      bool playing = state == _snd_voice_playing;
      if (state < _snd_voice_stopped) {
        continue;
      }
      // Deinitialized and silent: freed, and nothing more of it's read, as
      // whoever had it may be waiting to free what it plays
      if (state == _snd_voice_releasing && sys_atomic_get(&voice->level) == 0) {
        _snd_voice_reclaim(voice);
        continue;
      }
      // A stream's cleared whether it's mixed or not, and told after
      bool stream = voice->kind == _snd_voice_stream;
      bool ended = false;
      if (stream) {
        _snd_voice_skip(voice);
      }
      if (playing || sys_atomic_get(&voice->level) > 0) {
        _snd_voice_take(voice);
        if (!_snd_voice_render(voice, mixer->block, n, channels, playing,
                               _SND_VOICE_STARTS(word), mixer->fade_step,
                               gain)) {
          // Played through: stopped, unless it's been started, stopped or
          // deinitialized since, which a start's left for the next block
          uint32_t was = word;
          if (playing) {
            sys_atomic_compare_swap(&voice->state, &was,
                                    _SND_VOICE_WITH(word, _snd_voice_stopped));
          }
          ended = stream;
        }
      }
      if (stream && state != _snd_voice_releasing &&
          voice->stream->callback != NULL) {
        voice->stream->callback(voice->stream, ended, voice->stream->user);
      }

      // Faded out this block, once deinitialized: free
      if (state == _snd_voice_releasing && sys_atomic_get(&voice->level) == 0) {
        _snd_voice_reclaim(voice);
      }
    }
    for (size_t i = 0; i < n * channels; i++) {
      samples[i] = _snd_mixer_bend(mixer->block[i]);
    }
    samples += n * channels;
    frames -= n;
  }
  sys_atomic_set(&mixer->filling, 0);

  // Then any deinitialized while it filled, after it had passed them, which are
  // silent: see _snd_voice_release(), which sees it's not filling, or else is
  // seen here
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  for (size_t i = 0; i < SND_MIXER_VOICES; i++) {
    snd_voice_t *voice = &mixer->voices[i];
    if (_SND_VOICE_STATE(sys_atomic_get(&voice->state)) == _snd_voice_releasing &&
        sys_atomic_get(&voice->level) == 0) {
      _snd_voice_reclaim(voice);
    }
  }
}

bool snd_mixer_set_gain(snd_mixer_t *mixer, float gain) {
  // Written so that NaN's refused too
  if (mixer == NULL || mixer->block == NULL ||
      !(gain >= 0.0f && gain <= SND_MIXER_GAIN_MAX)) {
    return false;
  }
  sys_atomic_set(&mixer->gain, (uint32_t)(gain * 32768.0f + 0.5f));
  return true;
}

///////////////////////////////////////////////////////////////////////////////
// VOICES

// Claims a voice in the mixer, and sets it up: NULL if there's none free
static snd_voice_t *_snd_voice_init(snd_mixer_t *mixer, uint8_t kind,
                                    snd_wave_t wave, const snd_sample_t *sample,
                                    snd_stream_t *stream, float frequency,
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
    voice->freed = NULL;
    voice->mixer = mixer;
    voice->kind = kind;
    if (sample != NULL) {
      voice->sample = *sample;
    }
    voice->stream = stream;
    // Each voice's noise differs
    _snd_wave_init(&voice->wave, wave, 0x9E3779B9u * (uint32_t)(i + 1));
    voice->duty = 0.5f;
    voice->position = 0;
    voice->current[0] = voice->current[1] = 0;
    voice->target[0] = voice->target[1] = 0;
    voice->env = 0;
    voice->stage = _snd_envelope_idle;
    voice->started = 0;
    sys_atomic_set(&voice->level, 0);
    _snd_voice_put(voice, frequency, gain, 0.0f, &_snd_envelope_default);
    sys_atomic_set(&voice->state, _snd_voice_stopped);
    return voice;
  }
  return NULL;
}

snd_voice_t *snd_voice_init_wave(snd_mixer_t *mixer, snd_wave_t wave,
                                 float frequency, float gain) {
  uint32_t step;
  if (mixer == NULL || mixer->block == NULL ||
      (unsigned)wave > snd_wave_noise || !_snd_voice_valid(gain, 0.0f) ||
      !_snd_voice_step(mixer, _snd_voice_wave, (uint8_t)wave, NULL, frequency,
                       &step)) {
    return NULL;
  }
  return _snd_voice_init(mixer, _snd_voice_wave, wave, NULL, NULL, frequency,
                         gain);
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
  if (!_snd_voice_step(mixer, _snd_voice_sample, 0, sample, frequency,
                       &step)) {
    return NULL;
  }
  return _snd_voice_init(mixer, _snd_voice_sample, snd_wave_sine, sample,
                         NULL, frequency, gain);
}

snd_voice_t *snd_voice_init_stream(snd_mixer_t *mixer, snd_stream_t *stream,
                                   float gain) {
  // Played at its rate, as a sample without a root frequency is
  snd_sample_t rate = {.rate = stream != NULL ? stream->rate : 0};
  uint32_t step;
  if (mixer == NULL || mixer->block == NULL || stream == NULL ||
      !_snd_voice_valid(gain, 0.0f) ||
      !_snd_voice_step(mixer, _snd_voice_stream, 0, &rate, 0.0f, &step)) {
    return NULL;
  }
  uint32_t expected = 0;
  if (!sys_atomic_compare_swap(&stream->voice, &expected, 1)) {
    return NULL;
  }
  snd_voice_t *voice = _snd_voice_init(mixer, _snd_voice_stream,
                                       snd_wave_sine, &rate, stream, 0.0f, gain);
  if (voice == NULL) {
    sys_atomic_set(&stream->voice, 0);
  }
  return voice;
}

// Releases a voice, to be freed once it's silent: false if it's been already
static bool _snd_voice_release(snd_voice_t *voice) {
  uint32_t word = sys_atomic_get(&voice->state);
  do {
    uint32_t state = _SND_VOICE_STATE(word);
    if (state != _snd_voice_playing && state != _snd_voice_stopped) {
      return false;
    }
  } while (!sys_atomic_compare_swap(&voice->state, &word,
                                    _SND_VOICE_WITH(word, _snd_voice_releasing)));

  // Silent, and not being mixed: free now. A fill that starts from here sees
  // it released and silent, so frees it itself, reading nothing more of it,
  // and one that's under way frees it once it's done. Otherwise the mixer
  // frees it once it's faded out
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  if (sys_atomic_get(&voice->mixer->filling) == 0 &&
      sys_atomic_get(&voice->level) == 0) {
    _snd_voice_reclaim(voice);
  }
  return true;
}

void snd_voice_deinit(snd_voice_t *voice) {
  if (voice != NULL) {
    _snd_voice_release(voice);
  }
}

void snd_voice_deinit_wait(snd_voice_t *voice) {
  if (voice == NULL) {
    return;
  }
  // Set before it's released, as it can be freed at once
  sys_atomic_t freed;
  sys_atomic_init(&freed, 0);
  voice->freed = &freed;
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  if (!_snd_voice_release(voice)) {
    voice->freed = NULL;
    return;
  }
  while (sys_atomic_get(&freed) == 0) {
    sys_sleep_ms(1);
  }
}

void snd_voice_start(snd_voice_t *voice) {
  if (voice == NULL) {
    return;
  }
  // Playing, and counted, together: a stop and a start before its next
  // block start it again
  uint32_t word = sys_atomic_get(&voice->state);
  do {
    uint32_t state = _SND_VOICE_STATE(word);
    if (state != _snd_voice_stopped && state != _snd_voice_playing) {
      return;
    }
  } while (!sys_atomic_compare_swap(
      &voice->state, &word, _SND_VOICE_WITH(word + 8u, _snd_voice_playing)));
}

void snd_voice_stop(snd_voice_t *voice) {
  if (voice == NULL) {
    return;
  }
  uint32_t word = sys_atomic_get(&voice->state);
  do {
    if (_SND_VOICE_STATE(word) != _snd_voice_playing) {
      return;
    }
  } while (!sys_atomic_compare_swap(&voice->state, &word,
                                    _SND_VOICE_WITH(word, _snd_voice_stopped)));
}

bool snd_voice_set_frequency(snd_voice_t *voice, float frequency) {
  uint32_t step;
  // A sample without a root frequency only plays as recorded, and a stream
  // at its rate
  if (voice == NULL || !_snd_voice_alive(voice) ||
      (voice->kind != _snd_voice_wave && voice->sample.root == 0.0f) ||
      !_snd_voice_step(voice->mixer, voice->kind, voice->wave.shape,
                       &voice->sample, frequency, &step)) {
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

bool snd_voice_set_duty(snd_voice_t *voice, float duty) {
  // Written so that NaN's refused too
  if (voice == NULL || !_snd_voice_alive(voice) ||
      voice->kind != _snd_voice_wave || voice->wave.shape != snd_wave_square ||
      !(duty > 0.0f && duty < 1.0f)) {
    return false;
  }
  voice->duty = duty;
  _snd_voice_put(voice, voice->frequency, voice->gain, voice->pan,
                 &voice->shape);
  return true;
}

bool snd_voice_playing(const snd_voice_t *voice) {
  if (voice == NULL) {
    return false;
  }
  uint32_t state = _SND_VOICE_STATE(sys_atomic_get(&voice->state));
  return state == _snd_voice_playing ||
         (state == _snd_voice_stopped && sys_atomic_get(&voice->level) > 0);
}

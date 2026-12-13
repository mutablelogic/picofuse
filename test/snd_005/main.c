#include <math.h>
#include <picofuse/snd.h>
#include <picofuse/sys.h>
#include <test/test.h>

// snd_voice_init_sample(): refused with a wrong sample or gain. Mixed by
// calling the output's callback here, with an envelope that's at once and a
// gain of 1, so the output's the sample: played through once, then stopped;
// from its start each time it's started; at half its rate, interpolated
// between its frames; at another frequency from its root, faster or slower,
// and refused a frequency without one; looped from loop_start until it's
// stopped, and wrapped at once, however fast; and converted from another
// rate. One that plays through on a block's last frame stops then. Started
// again before it's played through, or stopped and started before the next
// block, it fades out from where it is, without a jump, then plays from its
// start: at once if it plays through while fading.

#define RATE 48000
#define BLOCK 480
#define LENGTH 100

static int16_t _sample[LENGTH];
static int16_t _sine[LENGTH];
static int16_t _samples[BLOCK];
static const snd_envelope_t _at_once = {.sustain = 1.0f};

static void _fill(snd_mixer_t *mixer) {
  snd_mixer_fill(NULL, _samples, BLOCK, mixer);
}

static snd_voice_t *_voice(snd_mixer_t *mixer, const snd_sample_t *sample) {
  snd_voice_t *voice = snd_voice_init_sample(mixer, sample, 1.0f);
  test_assert(voice != NULL);
  test_assert(snd_voice_set_envelope(voice, &_at_once));
  return voice;
}

// Silent from frame on
static bool _silent_from(size_t frame) {
  for (size_t i = frame; i < BLOCK; i++) {
    if (_samples[i] != 0) {
      sys_printf("%d at %u\n", (int)_samples[i], (unsigned)i);
      return false;
    }
  }
  return true;
}

test_main_sys(0) {
  for (size_t i = 0; i < LENGTH; i++) {
    _sample[i] = (int16_t)(((int)i - 50) * 500); // under the knee
  }
  snd_sample_t sample = {.samples = _sample, .length = LENGTH, .rate = RATE};

  // Refused
  snd_config_t config = {.rate = RATE, .channels = 1};
  snd_mixer_t *mixer = snd_mixer_init(&config);
  test_assert(mixer != NULL);
  test_assert(snd_voice_init_sample(NULL, &sample, 1.0f) == NULL);
  test_assert(snd_voice_init_sample(mixer, NULL, 1.0f) == NULL);
  test_assert(snd_voice_init_sample(mixer, &sample, 1.1f) == NULL);
  snd_sample_t wrong = sample;
  wrong.samples = NULL;
  test_assert(snd_voice_init_sample(mixer, &wrong, 1.0f) == NULL);
  wrong = sample;
  wrong.length = 0;
  test_assert(snd_voice_init_sample(mixer, &wrong, 1.0f) == NULL);
  wrong = sample;
  wrong.rate = 0;
  test_assert(snd_voice_init_sample(mixer, &wrong, 1.0f) == NULL);
  wrong = sample;
  wrong.root = -1.0f;
  test_assert(snd_voice_init_sample(mixer, &wrong, 1.0f) == NULL);
  wrong.root = 0.0f / 0.0f;
  test_assert(snd_voice_init_sample(mixer, &wrong, 1.0f) == NULL);
  wrong = sample;
  wrong.loop = true;
  wrong.loop_start = LENGTH;
  test_assert(snd_voice_init_sample(mixer, &wrong, 1.0f) == NULL);

  // Played through once, then stopped. Without a root frequency, it can't be
  // set to another
  snd_voice_t *voice = _voice(mixer, &sample);
  test_assert(!snd_voice_set_frequency(voice, 440.0f));
  test_assert(!snd_voice_set_frequency(voice, 0.0f));
  snd_voice_start(voice);
  _fill(mixer);
  for (size_t i = 0; i < LENGTH; i++) {
    test_assert(_samples[i] == _sample[i]);
  }
  test_assert(_silent_from(LENGTH));
  test_assert(!snd_voice_playing(voice));

  // Started again: from its start
  snd_voice_start(voice);
  _fill(mixer);
  test_assert(_samples[0] == _sample[0] && _samples[99] == _sample[99]);
  test_assert(_silent_from(LENGTH));

  // Started again before it's played through: it fades out from where it
  // is, then plays from its start, at once as it's played through. Its
  // first 50 frames played, then the last 50 fading, then from its start
  snd_voice_start(voice);
  snd_mixer_fill(NULL, _samples, 50, mixer);
  test_assert(_samples[0] == _sample[0] && _samples[49] == _sample[49]);
  snd_voice_start(voice);
  _fill(mixer);
  for (size_t i = 0; i < 50; i++) {
    int32_t v = _samples[i] < 0 ? -_samples[i] : _samples[i];
    int32_t was = _sample[50 + i] < 0 ? -_sample[50 + i] : _sample[50 + i];
    test_assert(v <= was);
  }
  test_assert(_samples[49] != _sample[99]); // faded
  for (size_t i = 0; i < LENGTH; i++) {
    test_assert(_samples[50 + i] == _sample[i]);
  }
  test_assert(_silent_from(50 + LENGTH));
  test_assert(!snd_voice_playing(voice));
  snd_voice_deinit(voice);

  // Looped, a sine, started again while it's playing, or stopped and started
  // before the next block: no jump, fading out over SND_MIXER_FADE_MS from
  // where it is, then from its start
  for (size_t i = 0; i < LENGTH; i++) {
    _sine[i] = (int16_t)(20000.0 * sin(2.0 * M_PI * (double)i / LENGTH));
  }
  snd_sample_t sine = {
      .samples = _sine, .length = LENGTH, .rate = RATE, .loop = true};
  for (size_t stopped = 0; stopped < 2; stopped++) {
    voice = _voice(mixer, &sine);
    snd_voice_start(voice);
    snd_mixer_fill(NULL, _samples, 75, mixer); // at a quarter of a cycle
    if (stopped) {
      snd_voice_stop(voice);
    }
    snd_voice_start(voice);
    _fill(mixer);
    int32_t prev = _sine[74];
    int32_t biggest = 0;
    for (size_t i = 0; i < BLOCK; i++) {
      int32_t d = _samples[i] - prev;
      d = d < 0 ? -d : d;
      biggest = d > biggest ? d : biggest;
      prev = _samples[i];
    }
    size_t fade = RATE * SND_MIXER_FADE_MS / 1000;
    size_t from = fade - 2;
    while (from < fade + 2 &&
           (_samples[from] != _sine[0] || _samples[from + 1] != _sine[1])) {
      from++;
    }
    sys_printf("started again: from %u, %d at most between frames\n",
               (unsigned)from, (int)biggest);
    test_assert(biggest < 2000 && from < fade + 2);
    for (size_t i = 0; from + i < BLOCK; i++) {
      test_assert(_samples[from + i] == _sine[i % LENGTH]);
    }
    test_assert(snd_voice_playing(voice));
    snd_voice_deinit(voice);
    _fill(mixer);
  }

  // Recorded at half the rate: twice as long, interpolated between frames
  sample.rate = RATE / 2;
  voice = _voice(mixer, &sample);
  snd_voice_start(voice);
  _fill(mixer);
  for (size_t i = 0; i < LENGTH - 1; i++) {
    test_assert(_samples[i * 2] == _sample[i]);
    test_assert(_samples[i * 2 + 1] == (_sample[i] + _sample[i + 1]) / 2);
  }
  test_assert(_silent_from(LENGTH * 2));
  snd_voice_deinit(voice);

  // With a root frequency: an octave up is twice as fast; an octave down,
  // half as fast; too fast is refused
  sample.rate = RATE;
  sample.root = 440.0f;
  voice = _voice(mixer, &sample);
  test_assert(snd_voice_set_frequency(voice, 880.0f));
  test_assert(!snd_voice_set_frequency(voice, 0.0f));
  test_assert(!snd_voice_set_frequency(voice, 440.0f * 70000.0f));
  snd_voice_start(voice);
  _fill(mixer);
  for (size_t i = 0; i < LENGTH / 2; i++) {
    test_assert(_samples[i] == _sample[i * 2]);
  }
  test_assert(_silent_from(LENGTH / 2));
  test_assert(snd_voice_set_frequency(voice, 220.0f));
  snd_voice_start(voice);
  _fill(mixer);
  test_assert(_samples[2] == _sample[1]);
  test_assert(_samples[3] == (_sample[1] + _sample[2]) / 2);
  test_assert(_silent_from(LENGTH * 2));
  snd_voice_deinit(voice);

  // Played through on the block's last frame: stopped then, so it starts
  // again at once
  sample.root = 0.0f;
  voice = _voice(mixer, &sample);
  snd_voice_start(voice);
  snd_mixer_fill(NULL, _samples, LENGTH, mixer);
  test_assert(_samples[LENGTH - 1] == _sample[LENGTH - 1]);
  test_assert(!snd_voice_playing(voice));
  snd_voice_start(voice);
  _fill(mixer);
  test_assert(_samples[0] == _sample[0] && _samples[1] == _sample[1]);
  snd_voice_deinit(voice);

  // A loop of one frame, at the fastest: its frame from the second on
  sample.root = 1.0f;
  sample.loop = true;
  sample.loop_start = LENGTH - 1;
  voice = _voice(mixer, &sample);
  test_assert(snd_voice_set_frequency(voice, 65535.0f));
  snd_voice_start(voice);
  _fill(mixer);
  test_assert(_samples[0] == _sample[0]);
  for (size_t i = 1; i < BLOCK; i++) {
    test_assert(_samples[i] == _sample[LENGTH - 1]);
  }
  snd_voice_deinit(voice);
  _fill(mixer);

  // Looped from frame 50, interpolated across the join, until it's stopped
  sample.root = 0.0f;
  sample.loop = true;
  sample.loop_start = 50;
  voice = _voice(mixer, &sample);
  snd_voice_start(voice);
  _fill(mixer);
  for (size_t i = 0; i < BLOCK; i++) {
    size_t frame = i < LENGTH ? i : 50 + (i - LENGTH) % 50;
    test_assert(_samples[i] == _sample[frame]);
  }
  test_assert(snd_voice_playing(voice));
  snd_voice_stop(voice);
  _fill(mixer);
  test_assert(_silent_from(0));
  test_assert(!snd_voice_playing(voice));
  snd_voice_deinit(voice);
  snd_mixer_deinit(mixer);

  // Recorded at 48 kHz, played at 44.1: 100 frames become 92
  config.rate = 44100;
  mixer = snd_mixer_init(&config);
  test_assert(mixer != NULL);
  sample.loop = false;
  voice = _voice(mixer, &sample);
  snd_voice_start(voice);
  _fill(mixer);
  test_assert(_samples[0] == _sample[0]);
  test_assert(_samples[91] != 0 && _silent_from(93));
  test_assert(!snd_voice_playing(voice));

  // Deinitialized while playing: freed once it's silent
  snd_voice_start(voice);
  snd_voice_deinit(voice);
  _fill(mixer);
  snd_voice_t *voices[SND_MIXER_VOICES];
  for (size_t i = 0; i < SND_MIXER_VOICES; i++) {
    voices[i] = snd_voice_init_sample(mixer, &sample, 0.1f);
    test_assert(voices[i] != NULL);
  }
  snd_mixer_deinit(mixer);
}

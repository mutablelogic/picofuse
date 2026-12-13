#include <math.h>
#include <picofuse/snd.h>
#include <picofuse/sys.h>
#include <test/test.h>

// snd_voice_set_frequency(), snd_voice_set_gain(), snd_voice_set_pan():
// refused for a NULL or deinitialized voice, or out of range. Mixed by calling
// the output's callback here, each takes effect from the next block: a new
// frequency, without a jump; a new gain, ramped to; a pan at constant power,
// as loud wherever it's panned, which mono ignores. Set while stopped,
// they're what it starts with.

#define RATE 48000
#define BLOCK 480 // 10 ms

static int16_t _samples[BLOCK * 2];

typedef struct {
  int32_t max;
  uint32_t rises; // crossings from negative to not
} _measure_t;

// One channel of the block
static _measure_t _measure(uint8_t channels, uint8_t channel) {
  _measure_t m = {INT32_MIN, 0};
  for (size_t i = 0; i < BLOCK; i++) {
    int32_t v = _samples[i * channels + channel];
    m.max = v > m.max ? v : m.max;
    if (i > 0 && _samples[(i - 1) * channels + channel] < 0 && v >= 0) {
      m.rises++;
    }
  }
  return m;
}

// Within 1% of what's expected
static bool _near(double value, double expected) {
  if (value > expected * 0.99 && value < expected * 1.01) {
    return true;
  }
  sys_printf("%.0f, not %.0f\n", value, expected);
  return false;
}

// No jump between samples, in one channel, bigger than limit
static bool _smooth(uint8_t channels, int16_t previous, int32_t limit) {
  for (size_t i = 0; i < BLOCK; i++) {
    int32_t now = _samples[i * channels];
    int32_t before = i > 0 ? _samples[(i - 1) * channels] : previous;
    if (now - before > limit || before - now > limit) {
      sys_printf("jump of %d at %u\n", (int)(now - before), (unsigned)i);
      return false;
    }
  }
  return true;
}

static void _fill(snd_mixer_t *mixer) {
  snd_mixer_fill(NULL, _samples, BLOCK, mixer);
}

test_main_sys(0) {
  test_assert(!snd_voice_set_frequency(NULL, 1000.0f));
  test_assert(!snd_voice_set_gain(NULL, 0.5f));
  test_assert(!snd_voice_set_pan(NULL, 0.0f));

  snd_config_t config = {.rate = RATE, .channels = 1};
  snd_mixer_t *mixer = snd_mixer_init(&config);
  test_assert(mixer != NULL);
  snd_voice_t *voice = snd_voice_init_wave(mixer, snd_wave_sine, 1000.0f, 0.5f);
  test_assert(voice != NULL);

  // Out of range
  test_assert(!snd_voice_set_frequency(voice, 0.0f));
  test_assert(!snd_voice_set_frequency(voice, RATE / 2.0f));
  test_assert(!snd_voice_set_frequency(voice, 0.0f / 0.0f));
  test_assert(!snd_voice_set_gain(voice, -0.1f));
  test_assert(!snd_voice_set_gain(voice, 1.1f));
  test_assert(!snd_voice_set_pan(voice, -1.1f));
  test_assert(!snd_voice_set_pan(voice, 1.1f));

  // A frequency so low its step's 0: gain and pan still change
  test_assert(snd_voice_set_frequency(voice, 1e-6f));
  test_assert(snd_voice_set_gain(voice, 0.4f));
  test_assert(snd_voice_set_pan(voice, 0.0f));

  // Set while stopped: started with. Frequencies which don't fit a whole
  // number of cycles in a block, so changes come mid-cycle
  test_assert(snd_voice_set_frequency(voice, 2013.0f));
  test_assert(snd_voice_set_gain(voice, 0.25f));
  snd_voice_start(voice);
  _fill(mixer);
  _fill(mixer);
  _measure_t m = _measure(1, 0);
  test_assert(m.rises >= 20 && m.rises <= 21);
  test_assert(m.max > 8150 && m.max <= 8192);

  // A new frequency, from the next block, without a jump: 1013 Hz at a
  // quarter of full scale is at most 8192 x 2pi x 1013 / 48000 = 1086 a
  // sample
  test_assert(snd_voice_set_frequency(voice, 1013.0f));
  int16_t last = _samples[BLOCK - 1];
  _fill(mixer);
  test_assert(_smooth(1, last, 2200)); // 2013 Hz's steepest: 2158
  m = _measure(1, 0);
  test_assert(m.rises >= 10 && m.rises <= 11);

  // A new gain, ramped to without a jump
  test_assert(snd_voice_set_gain(voice, 0.5f));
  last = _samples[BLOCK - 1];
  _fill(mixer);
  test_assert(_smooth(1, last, 2300));
  _fill(mixer);
  m = _measure(1, 0);
  test_assert(m.max > 16300 && m.max <= 16384);

  // Mono ignores pan
  test_assert(snd_voice_set_pan(voice, 1.0f));
  _fill(mixer);
  _fill(mixer);
  m = _measure(1, 0);
  test_assert(m.max > 16300 && m.max <= 16384);

  // Deinitialized: refused
  snd_voice_stop(voice);
  _fill(mixer);
  snd_voice_deinit(voice);
  test_assert(!snd_voice_set_frequency(voice, 1000.0f));
  test_assert(!snd_voice_set_gain(voice, 0.5f));
  test_assert(!snd_voice_set_pan(voice, 0.0f));
  snd_mixer_deinit(mixer);

  // Stereo: centred, both at 0.707 of the gain
  config.channels = 2;
  mixer = snd_mixer_init(&config);
  test_assert(mixer != NULL);
  voice = snd_voice_init_wave(mixer, snd_wave_sine, 1000.0f, 0.5f);
  snd_voice_start(voice);
  _fill(mixer);
  _fill(mixer);
  test_assert(_near(_measure(2, 0).max, 11585) &&
              _near(_measure(2, 1).max, 11585));

  // Left: the left at the gain, the right silent, ramped
  test_assert(snd_voice_set_pan(voice, -1.0f));
  _fill(mixer);
  _fill(mixer);
  test_assert(_near(_measure(2, 0).max, 16384));
  test_assert(_measure(2, 1).max == 0);

  // Half right: the left at cos(3 pi/8), the right at sin(3 pi/8)
  test_assert(snd_voice_set_pan(voice, 0.5f));
  _fill(mixer);
  _fill(mixer);
  test_assert(_near(_measure(2, 0).max, 6270));
  test_assert(_near(_measure(2, 1).max, 15137));

  // As loud wherever it's panned: the channels' power adds up the same
  for (int p = -4; p <= 4; p++) {
    test_assert(snd_voice_set_pan(voice, (float)p / 4.0f));
    _fill(mixer);
    _fill(mixer);
    double l = _measure(2, 0).max, r = _measure(2, 1).max;
    test_assert(_near(sqrt(l * l + r * r), 16384));
  }

  // Its mixer deinitialized: refused
  snd_mixer_deinit(mixer);
  test_assert(!snd_voice_set_frequency(voice, 1000.0f));
  test_assert(!snd_voice_set_gain(voice, 0.5f));
  test_assert(!snd_voice_set_pan(voice, 0.0f));
}

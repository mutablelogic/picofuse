#include <picofuse/snd.h>
#include <picofuse/sys.h>
#include <test/test.h>

// snd_mixer_init(), snd_voice_init_wave(): refused with a wrong config,
// frequency or gain, or with too many voices. Mixed by calling the output's
// callback here: silence with nothing playing; a sine at its frequency and
// gain, in both channels for stereo; two voices added, and bent towards full
// scale when too loud, not clipped; more frames than a block at once. The
// mixer's gain, refused out of range, scales every voice, ramped to, read
// each block; at twice, a wave's peak doesn't overflow. Voices fade in when they're
// started, and out when they're stopped or deinitialized, without a jump: a
// deinitialized voice's slot is free once it has.

#define RATE 48000
#define FRAMES 64
#define BLOCK 480 // 10 ms

static int16_t _samples[BLOCK * 2];

typedef struct {
  int32_t min, max;
  uint32_t rises; // crossings from negative to not
  double power;   // mean square
} _measure_t;

// One channel of the block
static _measure_t _measure(uint8_t channels, uint8_t channel) {
  _measure_t m = {INT32_MAX, INT32_MIN, 0, 0.0};
  for (size_t i = 0; i < BLOCK; i++) {
    int32_t v = _samples[i * channels + channel];
    m.min = v < m.min ? v : m.min;
    m.max = v > m.max ? v : m.max;
    if (i > 0 && _samples[(i - 1) * channels + channel] < 0 && v >= 0) {
      m.rises++;
    }
    m.power += (double)v * v / BLOCK;
  }
  return m;
}

static void _fill(snd_mixer_t *mixer) {
  snd_mixer_fill(NULL, _samples, BLOCK, mixer);
}

// No jump between samples bigger than a 1 kHz sine at half of full scale's
// steepest, 16384 x 2pi / 48 = 2145, and the fade's
static bool _smooth(int16_t previous) {
  for (size_t i = 0; i < BLOCK; i++) {
    int32_t step = (int32_t)_samples[i] - (i > 0 ? _samples[i - 1] : previous);
    if (step > 2300 || step < -2300) {
      sys_printf("jump of %d at %u\n", (int)step, (unsigned)i);
      return false;
    }
  }
  return true;
}

// A stream's callback, after each block: the mixer's gain to 0
static void _silence_mixer(snd_stream_t *stream, bool ended, void *mixer) {
  (void)stream;
  (void)ended;
  snd_mixer_set_gain(mixer, 0.0f);
}

static bool _silent(uint8_t channels) {
  for (size_t i = 0; i < BLOCK * channels; i++) {
    if (_samples[i] != 0) {
      return false;
    }
  }
  return true;
}

test_main_sys(0) {
  // Refused
  test_assert(snd_mixer_init(NULL) == NULL);
  test_assert(snd_mixer_init(&(snd_config_t){0}) == NULL);
  test_assert(snd_mixer_init(&(snd_config_t){.rate = RATE, .channels = 3}) ==
              NULL);
  snd_mixer_deinit(NULL);
  snd_mixer_fill(NULL, _samples, BLOCK, NULL);

  snd_config_t config = {.rate = RATE, .channels = 1, .frames = FRAMES};
  snd_mixer_t *mixer = snd_mixer_init(&config);
  test_assert(mixer != NULL);
  test_assert(snd_voice_init_wave(NULL, snd_wave_sine, 1000.0f, 0.5f) == NULL);
  test_assert(snd_voice_init_wave(mixer, snd_wave_sine, 0.0f, 0.5f) == NULL);
  test_assert(snd_voice_init_wave(mixer, snd_wave_sine, RATE / 2.0f, 0.5f) ==
              NULL);
  test_assert(snd_voice_init_wave(mixer, snd_wave_sine, 1000.0f, -0.1f) ==
              NULL);
  test_assert(snd_voice_init_wave(mixer, snd_wave_sine, 1000.0f, 1.1f) == NULL);
  test_assert(snd_voice_init_wave(mixer, snd_wave_sine, 0.0f / 0.0f, 0.5f) ==
              NULL);
  test_assert(!snd_voice_playing(NULL));
  snd_voice_start(NULL);
  snd_voice_stop(NULL);
  snd_voice_deinit(NULL);

  // Nothing playing: silence, from a block of noise
  for (size_t i = 0; i < BLOCK; i++) {
    _samples[i] = (int16_t)(i * 7919);
  }
  snd_voice_t *a = snd_voice_init_wave(mixer, snd_wave_sine, 1000.0f, 0.5f);
  test_assert(a != NULL && !snd_voice_playing(a));
  _fill(mixer);
  test_assert(_silent(1));

  // A sine: 10 cycles in 10 ms, at half of full scale. More frames than a
  // block, so it's mixed a block at a time
  snd_voice_start(a);
  test_assert(snd_voice_playing(a));
  _fill(mixer); // fading in
  test_assert(_smooth(0));
  test_assert(_samples[1] < 100);
  _fill(mixer);
  _measure_t m = _measure(1, 0);
  sys_printf("sine: min=%d max=%d rises=%u power=%.0f\n", (int)m.min,
             (int)m.max, (unsigned)m.rises, m.power);
  test_assert(m.max > 16300 && m.max <= 16384);
  test_assert(m.min < -16300 && m.min >= -16384);
  test_assert(m.rises >= 9 && m.rises <= 10);
  double expected = 16384.0 * 16384.0 / 2.0; // a sine's mean square
  test_assert(m.power > expected * 0.99 && m.power < expected * 1.01);

  // Two at once: added
  snd_voice_t *b = snd_voice_init_wave(mixer, snd_wave_sine, 3000.0f, 0.25f);
  test_assert(b != NULL);
  snd_voice_start(b);
  _fill(mixer);
  _fill(mixer);
  m = _measure(1, 0);
  expected = 16384.0 * 16384.0 / 2.0 + 8192.0 * 8192.0 / 2.0;
  test_assert(m.power > expected * 0.98 && m.power < expected * 1.02);

  // Stopped: faded out, then silence. Until it has, it's playing
  snd_voice_stop(b);
  _fill(mixer);
  snd_voice_stop(a);
  test_assert(snd_voice_playing(a));
  int16_t last = _samples[BLOCK - 1];
  _fill(mixer);
  test_assert(_smooth(last));
  test_assert(_samples[BLOCK - 1] == 0);
  test_assert(!snd_voice_playing(a));
  _fill(mixer);
  test_assert(_silent(1));

  // Started again while it's fading out: no jump
  snd_voice_start(a);
  _fill(mixer);
  _fill(mixer);
  snd_voice_stop(a);
  snd_mixer_fill(NULL, _samples, 50, mixer);
  last = _samples[49];
  snd_voice_start(a);
  _fill(mixer);
  test_assert(_smooth(last));
  snd_voice_stop(a);
  _fill(mixer);

  // As many voices as there are, and no more; once one's gone, another
  snd_voice_deinit(b);
  snd_voice_t *voices[SND_MIXER_VOICES];
  voices[0] = a;
  for (size_t i = 1; i < SND_MIXER_VOICES; i++) {
    voices[i] = snd_voice_init_wave(mixer, snd_wave_sine, 500.0f, 0.2f);
    test_assert(voices[i] != NULL);
  }
  test_assert(snd_voice_init_wave(mixer, snd_wave_sine, 500.0f, 0.2f) == NULL);

  // Too loud: bent towards full scale, not clipped or wrapped round. Eight
  // at 0.2, in step, peak at 1.6 times full scale
  for (size_t i = 1; i < SND_MIXER_VOICES; i++) {
    snd_voice_start(voices[i]);
  }
  _fill(mixer);
  _fill(mixer);
  m = _measure(1, 0);
  sys_printf("1.6 times full scale: %d to %d\n", (int)m.min, (int)m.max);
  test_assert(m.max > 31500 && m.max < INT16_MAX);
  test_assert(m.min < -31500 && m.min > -INT16_MAX);
  for (size_t i = 1; i < BLOCK; i++) {
    int32_t step = (int32_t)_samples[i] - _samples[i - 1];
    test_assert(step < 20000 && step > -20000); // no jump from wrapping
  }
  for (size_t i = 2; i < SND_MIXER_VOICES; i++) {
    snd_voice_stop(voices[i]);
  }
  _fill(mixer);

  // Deinitialized while playing: faded out, and only then is its slot free
  last = _samples[BLOCK - 1];
  snd_voice_deinit(voices[1]);
  test_assert(snd_voice_init_wave(mixer, snd_wave_sine, 500.0f, 0.2f) == NULL);
  _fill(mixer);
  test_assert(_smooth(last));
  test_assert(_samples[BLOCK - 1] == 0);
  voices[1] = snd_voice_init_wave(mixer, snd_wave_sine, 500.0f, 0.2f);
  test_assert(voices[1] != NULL);
  snd_mixer_deinit(mixer);

  // Stereo: the same in both channels
  config.channels = 2;
  mixer = snd_mixer_init(&config);
  test_assert(mixer != NULL);
  a = snd_voice_init_wave(mixer, snd_wave_sine, 1000.0f, 0.5f);
  snd_voice_start(a);
  _fill(mixer);
  _fill(mixer);
  for (size_t i = 0; i < BLOCK; i++) {
    test_assert(_samples[i * 2] == _samples[i * 2 + 1]);
  }
  m = _measure(2, 0);
  test_assert(m.rises >= 9 && m.rises <= 10);
  snd_mixer_deinit(mixer);

  // Its gain: refused out of range; half, ramped to; and twice, bent towards
  // full scale. Refused once it's deinitialized
  config.channels = 1;
  mixer = snd_mixer_init(&config);
  test_assert(mixer != NULL);
  test_assert(!snd_mixer_set_gain(NULL, 1.0f));
  test_assert(!snd_mixer_set_gain(mixer, -0.1f));
  test_assert(!snd_mixer_set_gain(mixer, SND_MIXER_GAIN_MAX + 0.1f));
  test_assert(!snd_mixer_set_gain(mixer, 0.0f / 0.0f));
  a = snd_voice_init_wave(mixer, snd_wave_sine, 1000.0f, 0.5f);
  snd_voice_start(a);
  _fill(mixer);
  _fill(mixer);
  m = _measure(1, 0);
  test_assert(m.max > 16300 && m.max <= 16384);
  test_assert(snd_mixer_set_gain(mixer, 0.5f));
  last = _samples[BLOCK - 1];
  _fill(mixer);
  test_assert(_smooth(last));
  _fill(mixer);
  m = _measure(1, 0);
  test_assert(m.max > 8150 && m.max <= 8192);
  test_assert(snd_mixer_set_gain(mixer, 2.0f));
  _fill(mixer);
  _fill(mixer);
  m = _measure(1, 0);
  sys_printf("full scale, bent: %d\n", (int)m.max);
  test_assert(m.max > 30600 && m.max < 30800); // 28672 + 4095 / 2
  test_assert(m.rises >= 9 && m.rises <= 10);
  snd_mixer_deinit(mixer);
  test_assert(!snd_mixer_set_gain(mixer, 1.0f));

  // At twice its gain, a wave's peak, which can be 32768, doesn't overflow:
  // a triangle this slow reaches it, and its top half stays above 0
  mixer = snd_mixer_init(&config);
  test_assert(mixer != NULL);
  test_assert(snd_mixer_set_gain(mixer, 2.0f));
  a = snd_voice_init_wave(mixer, snd_wave_triangle, 0.732421875f, 1.0f);
  test_assert(a != NULL);
  test_assert(snd_voice_set_envelope(a, &(snd_envelope_t){.sustain = 1.0f}));
  snd_voice_start(a);
  int32_t peak = 0;
  for (size_t f = 0; f < 49152; f += BLOCK) { // three quarters of a turn
    _fill(mixer);
    for (size_t i = 0; i < BLOCK; i++) {
      if (f + i >= 24576 && f + i < 40960) { // either side of its peak
        test_assert(_samples[i] > 0);
      }
      peak = _samples[i] > peak ? _samples[i] : peak;
    }
  }
  test_assert(peak > 30600 && peak < INT16_MAX);
  snd_mixer_deinit(mixer);

  // Its gain's read each block: changed after a fill's first block, by a
  // stream's callback, it's ramped to within the same fill
  mixer = snd_mixer_init(&config);
  test_assert(mixer != NULL);
  snd_stream_t *stream = snd_stream_init(RATE, 1, 1024);
  test_assert(stream != NULL);
  snd_stream_set_callback(stream, _silence_mixer, mixer);
  a = snd_voice_init_stream(mixer, stream, 1.0f);
  test_assert(a != NULL);
  test_assert(snd_voice_set_envelope(a, &(snd_envelope_t){.sustain = 1.0f}));
  int16_t level[BLOCK];
  for (size_t i = 0; i < BLOCK; i++) {
    level[i] = 16000;
  }
  test_assert(snd_stream_write(stream, level, BLOCK) == BLOCK);
  snd_voice_start(a);
  _fill(mixer);
  test_assert(_samples[0] == 16000 && _samples[FRAMES - 1] == 16000);
  test_assert(_samples[BLOCK - 1] == 0);
  snd_mixer_deinit(mixer);
  test_assert(snd_stream_deinit(stream));

  // Mixers: as many as there are, and no more
  snd_mixer_t *mixers[SND_MIXER_CAPACITY];
  for (size_t i = 0; i < SND_MIXER_CAPACITY; i++) {
    mixers[i] = snd_mixer_init(&config);
    test_assert(mixers[i] != NULL);
  }
  test_assert(snd_mixer_init(&config) == NULL);
  for (size_t i = 0; i < SND_MIXER_CAPACITY; i++) {
    snd_mixer_deinit(mixers[i]);
  }
}

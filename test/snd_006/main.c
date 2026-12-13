#include <picofuse/snd.h>
#include <picofuse/sys.h>
#include <test/test.h>

// snd_voice_init_wave(): refused a wrong wave, frequency or gain;
// snd_voice_set_duty(), a square's only, within 0 and 1. Mixed by calling the
// output's callback here, with an envelope that's at once and a gain of 1, so
// the output's the wave, through the mixer at a gain of 7/8, so it's under
// the knee where the mixer bends what's loud. At 100 Hz, a block's a turn: a square's high then
// low, a saw rises, and a triangle rises then falls, each where it should be
// away from its edges, and halfway on them, where it's smoothed. A square's
// duty moves its fall; at a frequency so low it doesn't move, it holds. Noise
// holds each level for a turn of its frequency, even when that's changed
// mid-turn, and differs between voices.

#define RATE 48000
#define BLOCK 480 // a turn at 100 Hz

static int16_t _samples[BLOCK];
static const snd_envelope_t _at_once = {.sustain = 1.0f};

static void _fill(snd_mixer_t *mixer) {
  snd_mixer_fill(NULL, _samples, BLOCK, mixer);
}

// Within of a wave's level at a frame, at the mixer's gain of 7/8, give or
// take its rounding
static bool _near(size_t frame, int32_t expected, int32_t within) {
  int32_t value = _samples[frame];
  expected = expected * 7 / 8;
  within = within * 7 / 8 + 1;
  if (value >= expected - within && value <= expected + within) {
    return true;
  }
  sys_printf("%d at %u, not %d\n", (int)value, (unsigned)frame, (int)expected);
  return false;
}

// A wave's first turn, in a voice of its own
static snd_voice_t *_play(snd_mixer_t *mixer, snd_wave_t wave,
                          float frequency) {
  snd_voice_t *voice = snd_voice_init_wave(mixer, wave, frequency, 1.0f);
  test_assert(voice != NULL);
  test_assert(snd_voice_set_envelope(voice, &_at_once));
  snd_voice_start(voice);
  _fill(mixer);
  return voice;
}

test_main_sys(0) {
  snd_config_t config = {.rate = RATE, .channels = 1};
  snd_mixer_t *mixer = snd_mixer_init(&config);
  test_assert(mixer != NULL);
  test_assert(snd_mixer_set_gain(mixer, 0.875f));

  // Refused
  test_assert(snd_voice_init_wave(NULL, snd_wave_square, 100.0f, 1.0f) ==
              NULL);
  test_assert(snd_voice_init_wave(mixer, (snd_wave_t)99, 100.0f, 1.0f) ==
              NULL);
  test_assert(snd_voice_init_wave(mixer, snd_wave_saw, 0.0f, 1.0f) == NULL);
  test_assert(snd_voice_init_wave(mixer, snd_wave_saw, RATE / 2, 1.0f) ==
              NULL);
  test_assert(snd_voice_init_wave(mixer, snd_wave_noise, RATE, 1.0f) == NULL);
  test_assert(snd_voice_init_wave(mixer, snd_wave_triangle, 100.0f, 1.1f) ==
              NULL);

  // Noise goes up to the rate
  snd_voice_t *voice =
      snd_voice_init_wave(mixer, snd_wave_noise, RATE - 1, 1.0f);
  test_assert(voice != NULL);
  test_assert(snd_voice_set_frequency(voice, RATE / 2));
  test_assert(!snd_voice_set_duty(voice, 0.5f)); // not a square
  snd_voice_deinit(voice);

  // A frequency so low its step's 0: held where it starts, high, not a
  // division by zero
  voice = _play(mixer, snd_wave_square, 1e-6f);
  test_assert(_near(0, 32767, 0) && _near(BLOCK - 1, 32767, 0));
  snd_voice_deinit(voice);
  _fill(mixer);

  // Square: high, smoothed halfway, low, smoothed halfway at the turn
  voice = _play(mixer, snd_wave_square, 100.0f);
  test_assert(_near(0, 0, 100));
  test_assert(_near(120, 32767, 0));
  test_assert(_near(240, 0, 100));
  test_assert(_near(360, -32767, 0));

  // Its duty: a quarter high
  test_assert(!snd_voice_set_duty(voice, 0.0f));
  test_assert(!snd_voice_set_duty(voice, 1.0f));
  test_assert(!snd_voice_set_duty(voice, 0.0f / 0.0f));
  test_assert(snd_voice_set_duty(voice, 0.25f));
  _fill(mixer);
  test_assert(_near(60, 32767, 0));
  test_assert(_near(120, 0, 100));
  test_assert(_near(180, -32767, 0));
  test_assert(_near(360, -32767, 0));
  snd_voice_deinit(voice);
  _fill(mixer);

  // Saw: rising through the turn, smoothed halfway at its fall
  voice = _play(mixer, snd_wave_saw, 100.0f);
  test_assert(_near(0, 0, 100));
  test_assert(_near(120, -16384, 2));
  test_assert(_near(240, 0, 2));
  test_assert(_near(360, 16384, 2));
  snd_voice_deinit(voice);
  _fill(mixer);

  // Triangle: up over half a turn, down over the other, its corners rounded
  voice = _play(mixer, snd_wave_triangle, 100.0f);
  test_assert(_near(0, -32768, 200));
  test_assert(_samples[0] > -32768 * 7 / 8);
  test_assert(_near(120, 0, 2));
  test_assert(_near(240, 32767, 200));
  test_assert(_samples[240] < 32767 * 7 / 8);
  test_assert(_near(360, 0, 2));
  snd_voice_deinit(voice);
  _fill(mixer);

  // Noise at 3000 Hz: a level each 16 frames
  voice = _play(mixer, snd_wave_noise, 3000.0f);
  size_t changes = 0;
  for (size_t i = 1; i < BLOCK; i++) {
    if (i % 16 != 0) {
      test_assert(_samples[i] == _samples[i - 1]);
    } else if (_samples[i] != _samples[i - 1]) {
      changes++;
    }
  }
  test_assert(changes > BLOCK / 16 / 2);

  // Another voice's: different. The first's stopped, but not deinitialized,
  // so the second's in a slot of its own
  int16_t first[BLOCK];
  for (size_t i = 0; i < BLOCK; i++) {
    first[i] = _samples[i];
  }
  snd_voice_stop(voice);
  _fill(mixer);
  test_assert(!snd_voice_playing(voice));
  snd_voice_t *other = _play(mixer, snd_wave_noise, 3000.0f);
  size_t same = 0;
  for (size_t i = 0; i < BLOCK; i++) {
    same += _samples[i] == first[i];
  }
  test_assert(same < BLOCK / 2);
  snd_voice_deinit(voice);
  snd_voice_deinit(other);
  _fill(mixer);

  // A turn is a turn of the phase, whatever the frequency is now: changed a
  // frame into a turn, its level's held until its phase turns
  snd_voice_t *changed =
      snd_voice_init_wave(mixer, snd_wave_noise, 3000.0f, 1.0f);
  test_assert(changed != NULL);
  test_assert(snd_voice_set_envelope(changed, &_at_once));
  snd_voice_start(changed);
  snd_mixer_fill(NULL, _samples, 1, mixer);
  int16_t level = _samples[0];
  test_assert(snd_voice_set_frequency(changed, 12000.0f));
  snd_mixer_fill(NULL, _samples, 5, mixer);
  test_assert(_samples[0] == level && _samples[3] == level);
  test_assert(_samples[4] != level);
  snd_voice_deinit(changed);
  snd_mixer_deinit(mixer);
}

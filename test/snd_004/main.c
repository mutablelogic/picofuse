#include <picofuse/snd.h>
#include <picofuse/sys.h>
#include <test/test.h>

// snd_voice_set_envelope(): refused for a NULL or deinitialized voice, or out
// of range. Mixed by calling the output's callback here: a voice rises over
// its attack, falls over its decay to its sustain level, holds it, and falls
// to silence over its release, and is only then not playing. Started again
// while it's releasing, it rises from where it is; started again while it's
// playing, or stopped and started before the next block, its attack starts
// again from where it is. An attack of 0 is at once;
// NULL puts back the fade. A sustain raised above it while it decays is ramped
// to.
//
// At 4800 Hz, 10 samples are a cycle: the loudest in each is the envelope,
// times the sine's loudest sample of the ten, sin(72 degrees) = 0.951.

#define RATE 48000
#define BLOCK 480 // 10 ms
#define CYCLE 10
#define PEAK (32767.0 * 0.951)

static int16_t _samples[BLOCK];

static void _fill(snd_mixer_t *mixer) {
  snd_mixer_fill(NULL, _samples, BLOCK, mixer);
}

// The envelope over the cycle starting at frame
static double _envelope(size_t frame) {
  int32_t loudest = 0;
  for (size_t i = frame; i < frame + CYCLE; i++) {
    int32_t v = _samples[i] < 0 ? -_samples[i] : _samples[i];
    loudest = v > loudest ? v : loudest;
  }
  return loudest / PEAK;
}

static bool _near(double value, double expected) {
  if (value > expected - 0.05 && value < expected + 0.05) {
    return true;
  }
  sys_printf("%.3f, not %.3f\n", value, expected);
  return false;
}

// The first and last cycles of the block
static double _first(void) { return _envelope(0); }
static double _last(void) { return _envelope(BLOCK - CYCLE); }

test_main_sys(0) {
  snd_envelope_t envelope = {
      .attack_ms = 10, .decay_ms = 10, .sustain = 0.5f, .release_ms = 10};
  test_assert(!snd_voice_set_envelope(NULL, &envelope));

  snd_config_t config = {.rate = RATE, .channels = 1};
  snd_mixer_t *mixer = snd_mixer_init(&config);
  test_assert(mixer != NULL);
  snd_voice_t *voice = snd_voice_init_wave(mixer, snd_wave_sine, 4800.0f, 1.0f);
  test_assert(voice != NULL);

  // Out of range
  test_assert(!snd_voice_set_envelope(
      voice, &(snd_envelope_t){.attack_ms = SND_ENVELOPE_MAX_MS + 1}));
  test_assert(!snd_voice_set_envelope(
      voice, &(snd_envelope_t){.decay_ms = SND_ENVELOPE_MAX_MS + 1}));
  test_assert(!snd_voice_set_envelope(
      voice, &(snd_envelope_t){.release_ms = SND_ENVELOPE_MAX_MS + 1}));
  test_assert(
      !snd_voice_set_envelope(voice, &(snd_envelope_t){.sustain = -0.1f}));
  test_assert(
      !snd_voice_set_envelope(voice, &(snd_envelope_t){.sustain = 1.1f}));
  test_assert(!snd_voice_set_envelope(
      voice, &(snd_envelope_t){.sustain = 0.0f / 0.0f}));

  // A block each: attack, decay, sustain
  test_assert(snd_voice_set_envelope(voice, &envelope));
  snd_voice_start(voice);
  _fill(mixer);
  test_assert(_near(_first(), 0.01));
  test_assert(_near(_envelope(BLOCK / 2 - CYCLE / 2), 0.5));
  test_assert(_near(_last(), 1.0));
  _fill(mixer);
  test_assert(_near(_first(), 1.0));
  test_assert(_near(_envelope(BLOCK / 2 - CYCLE / 2), 0.75));
  test_assert(_near(_last(), 0.5));
  _fill(mixer);
  test_assert(_near(_first(), 0.5));
  test_assert(_near(_last(), 0.5));

  // Release: from the sustain level to silence, and only then not playing
  snd_voice_stop(voice);
  test_assert(snd_voice_playing(voice));
  _fill(mixer);
  test_assert(_near(_first(), 0.5));
  test_assert(_near(_envelope(BLOCK / 2 - CYCLE / 2), 0.25));
  test_assert(_last() < 0.02);
  test_assert(!snd_voice_playing(voice));
  _fill(mixer);
  test_assert(_last() == 0.0);

  // Started again while releasing: it rises from where it is
  snd_voice_start(voice);
  _fill(mixer);
  _fill(mixer);
  _fill(mixer); // sustaining at 0.5
  snd_voice_stop(voice);
  snd_mixer_fill(NULL, _samples, BLOCK / 2, mixer); // released to 0.25
  test_assert(_near(_envelope(BLOCK / 2 - CYCLE), 0.25));
  snd_voice_start(voice);
  _fill(mixer);
  test_assert(_near(_first(), 0.25));
  test_assert(_near(_envelope(BLOCK / 4), 0.5));

  // Started again while it's playing: its attack starts again, from where it
  // is; and the same with a stop and a start before the next block
  for (size_t stopped = 0; stopped < 2; stopped++) {
    _fill(mixer);
    _fill(mixer);
    _fill(mixer); // sustaining at 0.5
    test_assert(_near(_last(), 0.5));
    if (stopped) {
      snd_voice_stop(voice);
    }
    snd_voice_start(voice);
    _fill(mixer);
    test_assert(_near(_first(), 0.5));
    test_assert(_near(_envelope(BLOCK / 4), 0.75));
  }

  // An attack of 0: at once
  snd_voice_stop(voice);
  _fill(mixer);
  _fill(mixer);
  test_assert(!snd_voice_playing(voice));
  test_assert(snd_voice_set_envelope(
      voice, &(snd_envelope_t){.attack_ms = 0, .sustain = 1.0f}));
  snd_voice_start(voice);
  _fill(mixer);
  test_assert(_near(_first(), 1.0));

  // NULL: the fade, which is over long before the end of the block
  test_assert(snd_voice_set_envelope(voice, NULL));
  snd_voice_stop(voice);
  _fill(mixer);
  test_assert(_near(_envelope(BLOCK / 4), 0.5)); // halfway through 5 ms
  test_assert(_near(_envelope(BLOCK / 2), 0.0));
  test_assert(!snd_voice_playing(voice));
  snd_voice_start(voice);
  _fill(mixer);
  test_assert(_near(_first(), 0.0));
  test_assert(_near(_envelope(BLOCK / 2), 1.0));

  // Sustain raised above the envelope while it decays: ramped to, not jumped
  snd_voice_stop(voice);
  _fill(mixer);
  test_assert(!snd_voice_playing(voice));
  test_assert(snd_voice_set_envelope(
      voice, &(snd_envelope_t){.decay_ms = 20, .sustain = 0.2f}));
  snd_voice_start(voice);
  _fill(mixer);
  test_assert(_near(_last(), 0.6)); // halfway down from 1 to 0.2
  test_assert(snd_voice_set_envelope(
      voice, &(snd_envelope_t){.decay_ms = 20, .sustain = 0.9f}));
  _fill(mixer);
  test_assert(_near(_first(), 0.6));
  test_assert(_near(_last(), 0.9));

  // Deinitialized: refused
  snd_voice_stop(voice);
  _fill(mixer);
  snd_voice_deinit(voice);
  test_assert(!snd_voice_set_envelope(voice, &envelope));
  snd_mixer_deinit(mixer);
}

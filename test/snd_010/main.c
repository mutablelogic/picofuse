#include <picofuse/snd.h>
#include <picofuse/sys.h>
#include <test/test.h>

// snd_voice_deinit_wait(): a voice that's never sounded is freed at once; one that's
// sounding is released over its envelope's release while another thread mixes, and
// only once it's silent and freed does it return, after which its slot's another
// voice's and nothing's mixed from its sample.

#define RATE 48000
#define BLOCK 480 // 10 ms
#define RELEASE_MS 100

static int16_t _samples[BLOCK * 2];    // this thread's
static int16_t _mixed[BLOCK * 2];      // the mixing thread's
static int16_t _level[RATE / 10];      // the sample: a level, held
static sys_atomic_t _blocks, _running, _stopped;
static snd_mixer_t *_mixer;

static void _fill(void) {
  snd_mixer_fill(NULL, _samples, BLOCK, _mixer);
}

// Mixes a block every millisecond or so, until it's told to stop
static void _mix(void *arg) {
  (void)arg;
  while (sys_atomic_get(&_running)) {
    snd_mixer_fill(NULL, _mixed, BLOCK, _mixer);
    sys_atomic_inc(&_blocks);
    sys_sleep_ms(1);
  }
  sys_atomic_set(&_stopped, 1);
}

static bool _silent(void) {
  for (size_t i = 0; i < BLOCK * 2; i++) {
    if (_samples[i] != 0) {
      return false;
    }
  }
  return true;
}

// Whether every slot can be had, then frees them
static bool _all_free(void) {
  snd_voice_t *voices[SND_MIXER_VOICES];
  bool all = true;
  for (size_t i = 0; i < SND_MIXER_VOICES; i++) {
    voices[i] = snd_voice_init_wave(_mixer, snd_wave_sine, 440.0f, 1.0f);
    all = all && voices[i] != NULL;
  }
  for (size_t i = 0; i < SND_MIXER_VOICES; i++) {
    snd_voice_deinit_wait(voices[i]);
  }
  return all;
}

test_main_sys(0) {
  snd_config_t config = {.rate = RATE, .channels = 2, .frames = BLOCK};
  _mixer = snd_mixer_init(&config);
  test_assert(_mixer != NULL);
  for (size_t i = 0; i < sizeof(_level) / sizeof(_level[0]); i++) {
    _level[i] = 10000;
  }
  snd_sample_t sample = {.samples = _level,
                         .length = sizeof(_level) / sizeof(_level[0]),
                         .rate = RATE,
                         .loop = true};
  snd_voice_deinit_wait(NULL);

  // Never sounded: freed at once, without mixing
  snd_voice_t *voice = snd_voice_init_sample(_mixer, &sample, 1.0f);
  test_assert(voice != NULL);
  snd_voice_deinit_wait(voice);
  test_assert(_all_free());

  // Started, and not yet mixed: freed at once too
  voice = snd_voice_init_sample(_mixer, &sample, 1.0f);
  test_assert(voice != NULL);
  snd_voice_start(voice);
  snd_voice_deinit_wait(voice);
  _fill();
  test_assert(_silent());
  test_assert(_all_free());

  // Sounding, with a release: waited for while another thread mixes
  voice = snd_voice_init_sample(_mixer, &sample, 1.0f);
  test_assert(voice != NULL);
  test_assert(snd_voice_set_envelope(
      voice, &(snd_envelope_t){.sustain = 1.0f, .release_ms = RELEASE_MS}));
  snd_voice_start(voice);
  for (int i = 0; i < 5; i++) {
    _fill();
  }
  test_assert(!_silent());
  sys_atomic_init(&_blocks, 0);
  sys_atomic_init(&_stopped, 0);
  sys_atomic_init(&_running, 1);
  test_assert(sys_thread_create(_mix, NULL));
  snd_voice_deinit_wait(voice);
  uint32_t blocks = sys_atomic_get(&_blocks);
  sys_atomic_set(&_running, 0);
  while (!sys_atomic_get(&_stopped)) {
    sys_sleep_ms(1);
  }
  sys_printf("[snd_010] freed after %u blocks\n", (unsigned)blocks);
  test_assert(blocks >= RELEASE_MS * RATE / 1000 / BLOCK);
  _fill();
  test_assert(_silent());
  test_assert(_all_free());

  snd_mixer_deinit(_mixer);
}

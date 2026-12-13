#include <picofuse/snd.h>
#include <picofuse/sys.h>
#include <test/test.h>

// snd_voice_deinit_wait(): a voice that's never sounded is freed at once. While
// another thread mixes, one that's sounding is freed only once it's released over
// its envelope's release, after which its slot's another voice's and nothing's
// mixed from its sample. A fill that's held in flight, inside a stream's callback,
// is waited for: a voice that's been mixed in it isn't freed before it's done, and
// one it had passed, silent, is freed as it ends, without another fill.

#define RATE 48000
#define BLOCK 480 // 10 ms
#define RELEASE_MS 100
#define HOLD_MS 50

typedef enum { _idle = 0, _once, _always, _quit } _mode_t;

static int16_t _samples[BLOCK * 2]; // this thread's
static int16_t _mixed[BLOCK * 2];   // the mixing thread's
static int16_t _level[RATE / 10];   // the sample: a level, held
static snd_mixer_t *_mixer;

// The mixing thread: what it does, how many blocks it's finished, whether it's idle,
// with no fill under way, and whether it's quit
static sys_atomic_t _mode, _blocks, _resting, _quitted;

// The hook, a stream's callback, which holds the fill it's in for HOLD_MS once
// it's asked to, and says when it was and when it let go
static sys_atomic_t _hold, _held;
static uint64_t _let_go;

static void _hook(snd_stream_t *stream, bool ended, void *user) {
  (void)stream;
  (void)ended;
  (void)user;
  if (sys_atomic_get(&_hold)) {
    sys_atomic_set(&_held, 1);
    sys_sleep_ms(HOLD_MS);
    _let_go = sys_timestamp_ms();
    sys_atomic_set(&_hold, 0);
  }
}

static void _mix(void *arg) {
  (void)arg;
  for (;;) {
    _mode_t mode = (_mode_t)sys_atomic_get(&_mode);
    if (mode == _quit) {
      break;
    }
    if (mode == _idle) {
      sys_atomic_set(&_resting, 1);
      sys_sleep_ms(1);
      continue;
    }
    sys_atomic_set(&_resting, 0);
    snd_mixer_fill(NULL, _mixed, BLOCK, _mixer);
    sys_atomic_inc(&_blocks);
    if (mode == _once) {
      sys_atomic_set(&_mode, _idle);
    }
    sys_sleep_ms(1);
  }
  sys_atomic_set(&_quitted, 1);
}

// Sets the mixing thread going
static void _set_mode(_mode_t mode) {
  sys_atomic_set(&_resting, 0);
  sys_atomic_set(&_mode, mode);
}

// Stops it, if it's mixing all the time, and waits until its last fill's done
static void _wait_idle(void) {
  uint32_t always = _always;
  sys_atomic_compare_swap(&_mode, &always, _idle);
  while (!sys_atomic_get(&_resting)) {
    sys_sleep_ms(1);
  }
}

static void _fill(void) {
  snd_mixer_fill(NULL, _samples, BLOCK, _mixer);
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
  snd_envelope_t release = {.sustain = 1.0f, .release_ms = RELEASE_MS};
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

  // The mixing thread, idle
  sys_atomic_init(&_mode, _idle);
  sys_atomic_init(&_blocks, 0);
  sys_atomic_init(&_resting, 0);
  sys_atomic_init(&_quitted, 0);
  sys_atomic_init(&_hold, 0);
  sys_atomic_init(&_held, 0);
  test_assert(sys_thread_create(_mix, NULL));

  // Sounding, with a release: waited for while the other thread mixes
  voice = snd_voice_init_sample(_mixer, &sample, 1.0f);
  test_assert(voice != NULL);
  test_assert(snd_voice_set_envelope(voice, &release));
  snd_voice_start(voice);
  for (int i = 0; i < 5; i++) {
    _fill();
  }
  test_assert(!_silent());
  sys_atomic_set(&_blocks, 0);
  _set_mode(_always);
  snd_voice_deinit_wait(voice);
  _wait_idle();
  uint32_t blocks = sys_atomic_get(&_blocks);
  sys_printf("[snd_010] freed after %u blocks\n", (unsigned)blocks);
  test_assert(blocks >= RELEASE_MS * RATE / 1000 / BLOCK);
  _fill();
  test_assert(_silent());
  test_assert(_all_free());

  // The hook: a stream's voice after the sample's, stopped, whose callback holds a
  // fill in flight once it's asked to
  snd_stream_t *stream = snd_stream_init(RATE, 1, BLOCK);
  test_assert(stream != NULL);
  test_assert(snd_stream_set_callback(stream, _hook, NULL));

  // Mixed in a fill which is held: not freed before that fill's done, and then once
  // it's released
  voice = snd_voice_init_sample(_mixer, &sample, 1.0f);
  snd_voice_t *hook = snd_voice_init_stream(_mixer, stream, 1.0f);
  test_assert(voice != NULL && hook != NULL);
  test_assert(snd_voice_set_envelope(voice, &release));
  snd_voice_start(voice);
  sys_atomic_set(&_hold, 1);
  sys_atomic_set(&_held, 0);
  sys_atomic_set(&_blocks, 0);
  _set_mode(_always);
  while (!sys_atomic_get(&_held)) {
    sys_sleep_ms(1);
  }
  snd_voice_deinit_wait(voice); // while the fill it's been mixed in is held
  uint64_t freed = sys_timestamp_ms();
  _wait_idle();
  blocks = sys_atomic_get(&_blocks);
  sys_printf("[snd_010] held, then freed after %u blocks\n", (unsigned)blocks);
  test_assert(freed >= _let_go);
  test_assert(blocks >= RELEASE_MS * RATE / 1000 / BLOCK);

  // Silent, and passed by a fill which is held: freed as that fill ends, though no
  // other fill follows it
  voice = snd_voice_init_sample(_mixer, &sample, 1.0f);
  test_assert(voice != NULL); // the slot before the hook's
  sys_atomic_set(&_hold, 1);
  sys_atomic_set(&_held, 0);
  sys_atomic_set(&_blocks, 0);
  _set_mode(_once);
  while (!sys_atomic_get(&_held)) {
    sys_sleep_ms(1);
  }
  snd_voice_deinit_wait(voice);
  freed = sys_timestamp_ms();
  _wait_idle();
  test_assert(freed >= _let_go);
  test_assert(sys_atomic_get(&_blocks) == 1);

  snd_voice_deinit_wait(hook);
  test_assert(snd_stream_deinit(stream));
  test_assert(_all_free());
  sys_atomic_set(&_mode, _quit);
  while (!sys_atomic_get(&_quitted)) {
    sys_sleep_ms(1);
  }
  snd_mixer_deinit(_mixer);
}

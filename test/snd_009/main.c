#include <math.h>
#include <picofuse/snd.h>
#include <picofuse/sys.h>
#include <stdlib.h>
#include <test/test.h>

#include "../snd_007/low_mp3.h"
#include "../snd_007/vbr_mp3.h"

// snd_player_init_mp3(): MP3s played from streams of their bytes, with the
// mixer filled a block at a time, and the player's events handled between
// them, as a run loop would, its callback called with each change, as its state
// says. Refused with wrong arguments, and a second player, as there's one.
// Played to its end, having played every frame, without an underrun, and
// ended; another, at another rate and channels, then sought in, paused where
// it is and resumed, sought past its end, playing on, and played to its end.
// Stopped, and silent. What isn't an MP3 fails. Played instead of what's
// playing: ended once, for that. Sought back once it's all been decoded,
// it plays from there. Played while a stop waits for it to fade out, it
// plays. Its gain to 0, silent. Freed, once its
// mixer's let go of it, it's made again; played with its queue full and
// nothing playing, it's refused, and stopped.

#define RATE 48000
#define BLOCK 256
#define LIMIT 1000 // blocks waited for, at most, about 5 s

static int16_t _samples[BLOCK * 2];
static sys_event_queue_t *_queue;
static snd_mixer_t *_mixer;
static size_t _ended, _failed;
static snd_player_event_t _told[64]; // what it's called back with
static size_t _tells;
static char _buffers[3][2600];

static void _callback(snd_player_t *player, const snd_player_state_t *state,
                      void *user) {
  (void)user;
  test_assert(snd_player_state(player).event == state->event);
  test_assert(_tells < sizeof(_told) / sizeof(_told[0]));
  _told[_tells++] = state->event;
  if (state->event == snd_player_ended) {
    _ended++;
  } else if (state->event == snd_player_failed) {
    _failed++;
  }
}

// What it's been called back with since, in order, and nothing else
static void _was_told(size_t n, const snd_player_event_t *events) {
  test_assert(_tells == n);
  for (size_t i = 0; i < n; i++) {
    test_assert(_told[i] == events[i]);
  }
  _tells = 0;
}
#define _WAS_TOLD(...)                                                         \
  do {                                                                         \
    const snd_player_event_t _e[] = {__VA_ARGS__};                             \
    _was_told(sizeof(_e) / sizeof(_e[0]), _e);                                 \
  } while (0)

static snd_player_event_t _event(const snd_player_t *player) {
  return snd_player_state(player).event;
}

static uint32_t _position(const snd_player_t *player) {
  return snd_player_state(player).position_ms;
}

// A stream of bytes
static sys_iostream_t *_source(size_t i, const unsigned char *data, size_t n) {
  test_assert(n < sizeof(_buffers[i]));
  sys_iostream_t *s = sys_string_open(_buffers[i], n + 1);
  test_assert(s != NULL);
  test_assert(sys_iostream_write(s, (const char *)data, n) == n);
  test_assert(sys_iostream_seek(s, 0, true) == 0);
  return s;
}

// A block mixed, then the player's events handled; its loudest sample
static int _block(void) {
  snd_mixer_fill(NULL, _samples, BLOCK, _mixer);
  sys_event_t event;
  while ((event = sys_event_queue_try_pop(_queue)) != NULL) {
    test_assert(snd_player_event_owned(event));
    test_assert(snd_player_pump(event));
  }
  int loudest = 0;
  for (size_t i = 0; i < BLOCK * 2; i++) {
    int v = abs(_samples[i]);
    loudest = v > loudest ? v : loudest;
  }
  return loudest;
}

static void _blocks(size_t n) {
  for (size_t i = 0; i < n; i++) {
    _block();
  }
}

// Blocks until it's called back, how many of them sounded
static size_t _until_called(size_t calls) {
  size_t sounded = 0;
  for (size_t i = 0; i < LIMIT && _ended + _failed < calls; i++) {
    sounded += _block() > 0;
  }
  test_assert(_ended + _failed == calls);
  return sounded;
}

static void _until_position(snd_player_t *player, uint32_t ms) {
  for (size_t i = 0; i < LIMIT && _position(player) < ms; i++) {
    _block();
  }
  test_assert(_position(player) >= ms);
}

test_main_sys(0) {
  _queue = sys_event_queue_init(16);
  test_assert(_queue != NULL);
  snd_config_t config = {.rate = RATE, .channels = 2, .frames = BLOCK};
  _mixer = snd_mixer_init(&config);
  test_assert(_mixer != NULL);

  // Refused
  test_assert(snd_player_init_mp3(NULL, _mixer, NULL, NULL) == NULL);
  test_assert(snd_player_init_mp3(_queue, NULL, NULL, NULL) == NULL);
  test_assert(!snd_player_play(NULL, _source(0, _vbr_mp3, _vbr_mp3_len)));
  test_assert(_event(NULL) == snd_player_stopped);
  test_assert(_position(NULL) == 0);
  test_assert(snd_player_state(NULL).duration_ms == 0);
  test_assert(!snd_player_event_owned(NULL));
  test_assert(!snd_player_event_owned((sys_event_t)_buffers));
  test_assert(!snd_player_pump((sys_event_t)_buffers));

  snd_player_t *player = snd_player_init_mp3(_queue, _mixer, _callback, NULL);
  test_assert(player != NULL);
  test_assert(snd_player_init_mp3(_queue, _mixer, NULL, NULL) == NULL);
  test_assert(!snd_player_play(player, NULL));
  test_assert(!snd_player_seek(player, 0));
  test_assert(!snd_player_set_gain(player, 1.5f));
  test_assert(!snd_player_set_gain(player, NAN));
  test_assert(_event(player) == snd_player_stopped);

  // Played to its end: every frame, then called back, and stopped
  test_assert(snd_player_play(player, _source(0, _vbr_mp3, _vbr_mp3_len)));
  test_assert(_event(player) == snd_player_playing);
  test_assert(!snd_player_seek(player, 500)); // not decoding yet
  size_t sounded = _until_called(1);
  test_assert(_ended == 1 && _failed == 0);
  test_assert(_event(player) == snd_player_ended);
  _WAS_TOLD(snd_player_playing, snd_player_ended);
  test_assert(snd_player_state(player).duration_ms == 1000);
  sys_printf("vbr: %u ms, %u blocks sounded\n",
             (unsigned)_position(player), (unsigned)sounded);
  test_assert(_position(player) >= 990 &&
              _position(player) <= 1000);
  test_assert(sounded >= RATE / BLOCK - 2 && sounded <= RATE / BLOCK + 4);
  test_assert(snd_player_state(player).underruns == 0);
  test_assert(!snd_player_seek(player, 0));

  // Another, at another rate and channels, sought in
  test_assert(snd_player_play(player, _source(1, _low_mp3, _low_mp3_len)));
  _until_position(player, 500);
  test_assert(snd_player_state(player).duration_ms == 2000);
  test_assert(snd_player_seek(player, 1500));
  _blocks(20);
  uint32_t at = _position(player);
  sys_printf("low: sought to 1500, at %u ms after 20 blocks\n", (unsigned)at);
  test_assert(at >= 1500 && at < 1500 + 20 * BLOCK * 1000 / RATE);

  // Paused where it is, and resumed
  snd_player_pause(player);
  _blocks(10);
  test_assert(_event(player) == snd_player_paused);
  at = _position(player);
  _blocks(10);
  test_assert(_position(player) == at);
  test_assert(_block() == 0);
  snd_player_resume(player);
  _blocks(10);
  test_assert(_event(player) == snd_player_playing);
  test_assert(_position(player) > at);

  // Sought past its end: played on, to its end
  at = _position(player);
  test_assert(snd_player_seek(player, 5000));
  _blocks(5);
  test_assert(_position(player) > at &&
              _position(player) < 2000);
  _until_called(2);
  test_assert(_ended == 2 && _failed == 0);
  test_assert(_position(player) >= 1990);
  _WAS_TOLD(snd_player_playing, snd_player_paused, snd_player_playing,
            snd_player_ended);
  test_assert(snd_player_state(player).underruns == 0);

  // Stopped, without calling back, and silent
  test_assert(snd_player_play(player, _source(0, _vbr_mp3, _vbr_mp3_len)));
  _blocks(30);
  test_assert(_position(player) > 0);
  snd_player_stop(player);
  test_assert(_event(player) == snd_player_stopped);
  test_assert(!snd_player_seek(player, 0));
  _blocks(10);
  test_assert(_block() == 0);
  test_assert(_ended == 2 && _failed == 0);
  _WAS_TOLD(snd_player_playing, snd_player_stopped);

  // What isn't an MP3
  static const unsigned char _text[] = "this isn't an MP3, it's some text";
  test_assert(snd_player_play(player, _source(0, _text, sizeof(_text))));
  _until_called(3);
  test_assert(_failed == 1);
  test_assert(_event(player) == snd_player_failed);
  _WAS_TOLD(snd_player_playing, snd_player_failed);

  // Played instead of what's playing: called back for that only
  test_assert(snd_player_play(player, _source(0, _vbr_mp3, _vbr_mp3_len)));
  _blocks(20);
  test_assert(snd_player_play(player, _source(1, _low_mp3, _low_mp3_len)));
  _until_called(4);
  test_assert(_ended == 3 && _failed == 1);
  _WAS_TOLD(snd_player_playing, snd_player_ended);
  test_assert(snd_player_state(player).duration_ms == 2000);
  test_assert(_position(player) >= 1990);

  // Sought back once it's all been decoded, near its end: from there
  test_assert(snd_player_play(player, _source(1, _low_mp3, _low_mp3_len)));
  _until_position(player, 1900); // its last 170 ms held
  test_assert(snd_player_seek(player, 200));
  _blocks(20);
  at = _position(player);
  sys_printf("low: sought back to 200, at %u ms after 20 blocks\n",
             (unsigned)at);
  test_assert(at >= 200 && at < 200 + 20 * BLOCK * 1000 / RATE);
  _until_called(5);
  test_assert(_ended == 4 && _failed == 1);
  _WAS_TOLD(snd_player_playing, snd_player_ended);

  // Played while a stop's waiting for it to fade out: played
  test_assert(snd_player_play(player, _source(0, _vbr_mp3, _vbr_mp3_len)));
  _blocks(30);
  snd_player_stop(player);
  sys_event_t event;
  while ((event = sys_event_queue_try_pop(_queue)) != NULL) {
    test_assert(snd_player_pump(event));
  }
  test_assert(snd_player_play(player, _source(1, _low_mp3, _low_mp3_len)));
  test_assert(_event(player) == snd_player_playing);
  _until_called(6);
  test_assert(_ended == 5 && _failed == 1);
  test_assert(_event(player) == snd_player_ended);
  test_assert(_position(player) >= 1990);
  _WAS_TOLD(snd_player_playing, snd_player_stopped, snd_player_playing,
            snd_player_ended);

  // Its gain to 0: silent, once it's ramped there
  test_assert(snd_player_play(player, _source(2, _low_mp3, _low_mp3_len)));
  _until_position(player, 200);
  test_assert(_block() > 0);
  test_assert(snd_player_set_gain(player, 0.0f));
  _blocks(10);
  test_assert(_block() == 0);

  // Freed, once its mixer has let go of it, and made again
  snd_mixer_deinit(_mixer);
  snd_player_deinit(player);
  _mixer = snd_mixer_init(&config);
  test_assert(_mixer != NULL);
  player = snd_player_init_mp3(_queue, _mixer, _callback, NULL);
  test_assert(player != NULL);

  // Played with its queue full, and nothing playing: refused, and stopped
  size_t full = 0;
  while (sys_event_queue_try_push(_queue, (sys_event_t)_buffers)) {
    full++;
  }
  test_assert(full > 0);
  test_assert(!snd_player_play(player, _source(0, _vbr_mp3, _vbr_mp3_len)));
  test_assert(_event(player) == snd_player_stopped);
  while (sys_event_queue_try_pop(_queue) != NULL) {
  }
  test_assert(snd_player_play(player, _source(0, _vbr_mp3, _vbr_mp3_len)));
  _until_called(7);
  test_assert(_event(player) == snd_player_ended);
  snd_mixer_deinit(_mixer);
  snd_player_deinit(player);
  sys_event_queue_deinit(_queue);
}

#include <math.h>
#include <picofuse/snd.h>
#include <picofuse/sys.h>
#include <stdlib.h>
#include <test/test.h>

#include "../snd_007/low_mp3.h"
#include "../snd_007/vbr_mp3.h"

// snd_player_init(): MP3s played from streams of their bytes, with the mixer
// filled a block at a time, and the player's events handled between them, as
// a run loop would. Refused with wrong arguments, and a second player, as
// there's one. Played to its end, called back once, and stopped, having
// played every frame, without an underrun; another, at another rate and
// channels, then sought in, paused where it is and resumed, sought past its
// end, playing on, and played to its end. Stopped, without calling back, and
// silent. What isn't an MP3 fails. Played instead of what's playing, called
// back once, for that. Its gain to 0, silent. Freed, once its mixer's let go
// of it, it's made again.

#define RATE 48000
#define BLOCK 256
#define LIMIT 1000 // blocks waited for, at most, about 5 s

static int16_t _samples[BLOCK * 2];
static sys_event_queue_t *_queue;
static snd_mixer_t *_mixer;
static size_t _ended, _failed;
static char _buffers[3][2600];

static void _callback(snd_player_t *player, snd_player_event_t event,
                      void *user) {
  (void)player;
  (void)user;
  if (event == snd_player_ended) {
    _ended++;
  } else {
    _failed++;
  }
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
  for (size_t i = 0; i < LIMIT && snd_player_position_ms(player) < ms; i++) {
    _block();
  }
  test_assert(snd_player_position_ms(player) >= ms);
}

test_main_sys(0) {
  _queue = sys_event_queue_init(16);
  test_assert(_queue != NULL);
  snd_config_t config = {.rate = RATE, .channels = 2, .frames = BLOCK};
  _mixer = snd_mixer_init(&config);
  test_assert(_mixer != NULL);

  // Refused
  test_assert(snd_player_init(NULL, _mixer, NULL, NULL) == NULL);
  test_assert(snd_player_init(_queue, NULL, NULL, NULL) == NULL);
  test_assert(!snd_player_play(NULL, _source(0, _vbr_mp3, _vbr_mp3_len)));
  test_assert(snd_player_state(NULL) == snd_player_stopped);
  test_assert(snd_player_position_ms(NULL) == 0);
  test_assert(!snd_player_event_owned(NULL));
  test_assert(!snd_player_event_owned((sys_event_t)_buffers));
  test_assert(!snd_player_pump((sys_event_t)_buffers));

  snd_player_t *player = snd_player_init(_queue, _mixer, _callback, NULL);
  test_assert(player != NULL);
  test_assert(snd_player_init(_queue, _mixer, NULL, NULL) == NULL);
  test_assert(!snd_player_play(player, NULL));
  test_assert(!snd_player_seek(player, 0));
  test_assert(!snd_player_set_gain(player, 1.5f));
  test_assert(!snd_player_set_gain(player, NAN));
  test_assert(snd_player_state(player) == snd_player_stopped);

  // Played to its end: every frame, then called back, and stopped
  test_assert(snd_player_play(player, _source(0, _vbr_mp3, _vbr_mp3_len)));
  test_assert(snd_player_state(player) == snd_player_playing);
  test_assert(!snd_player_seek(player, 500)); // not decoding yet
  size_t sounded = _until_called(1);
  test_assert(_ended == 1 && _failed == 0);
  test_assert(snd_player_state(player) == snd_player_stopped);
  test_assert(snd_player_duration_ms(player) == 1000);
  sys_printf("vbr: %u ms, %u blocks sounded\n",
             (unsigned)snd_player_position_ms(player), (unsigned)sounded);
  test_assert(snd_player_position_ms(player) >= 990 &&
              snd_player_position_ms(player) <= 1000);
  test_assert(sounded >= RATE / BLOCK - 2 && sounded <= RATE / BLOCK + 4);
  test_assert(snd_player_underruns(player) == 0);
  test_assert(!snd_player_seek(player, 0));

  // Another, at another rate and channels, sought in
  test_assert(snd_player_play(player, _source(1, _low_mp3, _low_mp3_len)));
  _until_position(player, 500);
  test_assert(snd_player_duration_ms(player) == 2000);
  test_assert(snd_player_seek(player, 1500));
  _blocks(20);
  uint32_t at = snd_player_position_ms(player);
  sys_printf("low: sought to 1500, at %u ms after 20 blocks\n", (unsigned)at);
  test_assert(at >= 1500 && at < 1500 + 20 * BLOCK * 1000 / RATE);

  // Paused where it is, and resumed
  snd_player_pause(player);
  _blocks(10);
  test_assert(snd_player_state(player) == snd_player_paused);
  at = snd_player_position_ms(player);
  _blocks(10);
  test_assert(snd_player_position_ms(player) == at);
  test_assert(_block() == 0);
  snd_player_resume(player);
  _blocks(10);
  test_assert(snd_player_state(player) == snd_player_playing);
  test_assert(snd_player_position_ms(player) > at);

  // Sought past its end: played on, to its end
  at = snd_player_position_ms(player);
  test_assert(snd_player_seek(player, 5000));
  _blocks(5);
  test_assert(snd_player_position_ms(player) > at &&
              snd_player_position_ms(player) < 2000);
  _until_called(2);
  test_assert(_ended == 2 && _failed == 0);
  test_assert(snd_player_position_ms(player) >= 1990);
  test_assert(snd_player_underruns(player) == 0);

  // Stopped, without calling back, and silent
  test_assert(snd_player_play(player, _source(0, _vbr_mp3, _vbr_mp3_len)));
  _blocks(30);
  test_assert(snd_player_position_ms(player) > 0);
  snd_player_stop(player);
  test_assert(snd_player_state(player) == snd_player_stopped);
  test_assert(!snd_player_seek(player, 0));
  _blocks(10);
  test_assert(_block() == 0);
  test_assert(_ended == 2 && _failed == 0);

  // What isn't an MP3
  static const unsigned char _text[] = "this isn't an MP3, it's some text";
  test_assert(snd_player_play(player, _source(0, _text, sizeof(_text))));
  _until_called(3);
  test_assert(_failed == 1);
  test_assert(snd_player_state(player) == snd_player_stopped);

  // Played instead of what's playing: called back for that only
  test_assert(snd_player_play(player, _source(0, _vbr_mp3, _vbr_mp3_len)));
  _blocks(20);
  test_assert(snd_player_play(player, _source(1, _low_mp3, _low_mp3_len)));
  _until_called(4);
  test_assert(_ended == 3 && _failed == 1);
  test_assert(snd_player_duration_ms(player) == 2000);
  test_assert(snd_player_position_ms(player) >= 1990);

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
  player = snd_player_init(_queue, _mixer, _callback, NULL);
  test_assert(player != NULL);
  snd_mixer_deinit(_mixer);
  snd_player_deinit(player);
  sys_event_queue_deinit(_queue);
}

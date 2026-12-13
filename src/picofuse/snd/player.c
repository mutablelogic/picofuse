#include "private.h"
#include <picofuse/sys.h>
#include <string.h>

// A player decodes an MP3 from its source into a stream, which its voice
// plays. It's driven by its own events, posted to the run loop's queue, of
// which there's one at most, posted or being handled: `posted` is set before
// one's pushed, and cleared once it's been handled, when the player looks for
// more to do and posts another if there is. The mixer, after each block,
// does the same (see _snd_player_mixed()). `pumping` keeps out an event from
// before the player was freed, should its slot have been taken again.
//
// What's asked of it, from any thread, is put under a lock, for the event to
// take: playing, stopping, pausing, resuming, seeking, and its gain. Playing
// another MP3, stopping and seeking wait for its voice to fade out first:
// the stream's then cleared, and the voice started again once the stream's
// half full, or the MP3's all decoded.
//
// Its position is where its voice has played up to in the stream, from where
// it was last cleared: the stream's tail then, and the frame there.

///////////////////////////////////////////////////////////////////////////////
// LOCK

#ifdef SYSTEM_NAME_PICO
#include "../sys/pico/sync.h"
#define _SND_PLAYER_LOCK() _sys_sync_pool_lock()
#define _SND_PLAYER_UNLOCK() _sys_sync_pool_unlock()
#else
#include <pthread.h>
static pthread_mutex_t _snd_player_lock = PTHREAD_MUTEX_INITIALIZER;
#define _SND_PLAYER_LOCK() pthread_mutex_lock(&_snd_player_lock)
#define _SND_PLAYER_UNLOCK() pthread_mutex_unlock(&_snd_player_lock)
#endif

///////////////////////////////////////////////////////////////////////////////
// CONSTANTS

#define _SND_PLAYER_HELD 4096 // frames its stream holds
#define _SND_PLAYER_START 2048 // frames held before its voice starts
#define _SND_PLAYER_MOST 1152 // frames the decoder calls back with, at most
#define _SND_PLAYER_CHUNK 512 // bytes read from its source at a time

// What's asked of it
#define _SND_PLAYER_PLAY 1u
#define _SND_PLAYER_STOP 2u
#define _SND_PLAYER_PAUSE 4u
#define _SND_PLAYER_RESUME 8u
#define _SND_PLAYER_SEEK 16u
#define _SND_PLAYER_GAIN 32u

// What it's waiting for
#define _SND_PLAYER_ROOM 1u  // room in the stream, to decode
#define _SND_PLAYER_QUIET 2u // its voice to fade out, to act

// Its slot
#define _SND_PLAYER_FREE 0u
#define _SND_PLAYER_USED 1u
#define _SND_PLAYER_CHANGING 2u // being made or freed

///////////////////////////////////////////////////////////////////////////////
// TYPES

// What waits for the voice to fade out
typedef enum {
  _snd_player_none = 0,
  _snd_player_stop,
  _snd_player_play,
  _snd_player_seek,
} _snd_player_action_t;

struct snd_player_t {
  sys_atomic_t used;
  sys_atomic_t posted;  // an event's posted, or being handled
  sys_atomic_t pumping; // one's being handled
  sys_event_queue_t *queue;
  snd_mixer_t *mixer;
  snd_player_callback_t callback;
  void *user;
  snd_mp3_t *mp3;

  // What's asked of it, under the lock
  uint32_t request;
  sys_iostream_t *next; // to play
  uint32_t seek_ms;
  float gain;
  sys_atomic_t requested; // there's a request

  // For any thread
  sys_atomic_t state;
  sys_atomic_t wants;      // what it's waiting for
  sys_atomic_t drained;    // its voice has played its stream's end
  sys_atomic_t rate;       // its stream's, or 0
  sys_atomic_t base_frame; // the frame at base_tail
  sys_atomic_t base_tail;  // its stream's tail, when it was cleared
  sys_atomic_t duration_ms;
  sys_atomic_t underruns;

  // Its events'
  sys_iostream_t *source;
  snd_stream_t *stream;
  snd_voice_t *voice;
  snd_stream_t *gone; // to free once its voice has gone
  uint8_t action;
  uint32_t action_ms;
  sys_iostream_t *action_source;
  bool read;     // its source's been read to its end
  bool decoded;  // the decoder's called back with its end
  bool known;    // its first frames have been decoded
  bool starting; // its voice is started once the stream's half full
  float voice_gain;
  uint8_t data[_SND_PLAYER_CHUNK];
  size_t data_len, data_pos;
};

///////////////////////////////////////////////////////////////////////////////
// GLOBALS

static snd_player_t _snd_player_pool[SND_PLAYER_POOL_CAPACITY];

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

// Posts its event, unless one's posted already
static void _snd_player_post(snd_player_t *player) {
  uint32_t expected = 0;
  if (!sys_atomic_compare_swap(&player->posted, &expected, 1)) {
    return;
  }
  if (!sys_event_queue_try_push(player->queue, (sys_event_t)player)) {
    sys_atomic_set(&player->posted, 0); // the mixer tries again
  }
}

// Whether there's something for an event to do. From any thread, or the
// mixer's interrupt
static bool _snd_player_work(snd_player_t *player) {
  if (sys_atomic_get(&player->requested) != 0 ||
      sys_atomic_get(&player->drained) != 0) {
    return true;
  }
  uint32_t wants = sys_atomic_get(&player->wants);
  if ((wants & _SND_PLAYER_QUIET) && !snd_voice_playing(player->voice)) {
    return true;
  }
  if (wants & _SND_PLAYER_ROOM) {
    const snd_stream_t *stream = player->stream;
    return stream == NULL || snd_stream_room(stream) >= _SND_PLAYER_MOST;
  }
  return false;
}

// After each of the mixer's blocks
static void _snd_player_mixed(snd_stream_t *stream, bool ended, void *user) {
  (void)stream;
  snd_player_t *player = user;
  if (ended) {
    sys_atomic_set(&player->drained, 1);
  }
  if (sys_atomic_get(&player->used) == _SND_PLAYER_USED &&
      _snd_player_work(player)) {
    _snd_player_post(player);
  }
}

// Clears the stream, for what's decoded next, from frame
static void _snd_player_clear(snd_player_t *player, uint32_t frame) {
  sys_atomic_set(&player->drained, 0);
  if (player->stream == NULL) {
    return;
  }
  sys_atomic_set(&player->base_frame, frame);
  sys_atomic_set(&player->base_tail, sys_atomic_get(&player->stream->head));
  snd_stream_clear(player->stream);
  player->starting = true;
}

// A stream and its voice, for frames at a rate and channels, if there isn't
// one for them, from position
static void _snd_player_stream(snd_player_t *player,
                               const snd_mp3_info_t *info, uint64_t position) {
  snd_stream_t *stream = player->stream;
  if (stream != NULL && stream->rate == info->rate &&
      stream->channels == info->channels) {
    return;
  }
  if (player->voice != NULL) {
    snd_voice_deinit(player->voice);
    player->voice = NULL;
  }
  if (stream != NULL && !snd_stream_deinit(stream)) {
    if (player->gone != NULL && !snd_stream_deinit(player->gone)) {
      // Rare, changing twice in a moment: kept, rather than waited for
    }
    player->gone = stream;
  }
  sys_atomic_set(&player->rate, 0);
  player->stream = NULL;
  stream = snd_stream_init(info->rate, info->channels, _SND_PLAYER_HELD);
  if (stream == NULL) {
    return;
  }
  snd_stream_set_callback(stream, _snd_player_mixed, player);
  snd_voice_t *voice =
      snd_voice_init_stream(player->mixer, stream, player->voice_gain);
  if (voice == NULL) {
    snd_stream_deinit(stream);
    return;
  }
  player->voice = voice;
  sys_atomic_set(&player->base_frame, (uint32_t)position);
  sys_atomic_set(&player->base_tail, 0);
  player->stream = stream;
  sys_atomic_set(&player->rate, info->rate);
  player->starting = true;
}

// From the decoder, as an event writes to it: to the stream
static void _snd_player_decoded(const snd_mp3_info_t *info, uint64_t position,
                                const int16_t *frames, size_t n, void *user) {
  snd_player_t *player = user;
  if (n == 0) {
    player->decoded = true;
    snd_stream_write(player->stream, NULL, 0);
    return;
  }
  if (!player->known) {
    player->known = true;
    sys_atomic_set(&player->duration_ms,
                   (uint32_t)(info->frames * 1000u / info->rate));
  }
  _snd_player_stream(player, info, position);
  snd_stream_write(player->stream, frames, n);
}

static void _snd_player_close(sys_iostream_t **source) {
  if (*source != NULL) {
    sys_iostream_close(*source);
    *source = NULL;
  }
}

// Plays from scratch: the decoder and the stream
static void _snd_player_restart(snd_player_t *player, uint32_t frame) {
  player->read = player->decoded = false;
  player->data_len = player->data_pos = 0;
  _snd_player_clear(player, frame);
}

// What waited for the voice to fade out
static void _snd_player_act(snd_player_t *player) {
  switch (player->action) {
  case _snd_player_stop:
    _snd_player_close(&player->source);
    snd_mp3_reset(player->mp3);
    _snd_player_restart(player, 0);
    sys_atomic_set(&player->state, snd_player_stopped);
    break;
  case _snd_player_play:
    _snd_player_close(&player->source);
    player->source = player->action_source;
    player->action_source = NULL;
    snd_mp3_reset(player->mp3);
    player->known = false;
    sys_atomic_set(&player->duration_ms, 0);
    _snd_player_restart(player, 0);
    break;
  case _snd_player_seek: {
    uint32_t rate = sys_atomic_get(&player->rate);
    uint64_t frame = (uint64_t)player->action_ms * rate / 1000u;
    int64_t offset = rate > 0 ? snd_mp3_seek(player->mp3, frame) : -1;
    if (offset >= 0) {
      if (sys_iostream_seek(player->source, (ptrdiff_t)offset, true) ==
          (ptrdiff_t)offset) {
        _snd_player_restart(player, (uint32_t)frame);
      } else {
        // The decoder's moved, but the source can't: it's lost its place
        _snd_player_close(&player->source);
        _snd_player_restart(player, 0);
        sys_atomic_set(&player->state, snd_player_stopped);
        if (player->callback != NULL) {
          player->callback(player, snd_player_failed, player->user);
        }
      }
    } else if (sys_atomic_get(&player->state) == snd_player_playing) {
      snd_voice_start(player->voice); // on where it was
    }
    break;
  }
  default:
    break;
  }
  player->action = _snd_player_none;
}

// Takes what's been asked of it
static void _snd_player_take(snd_player_t *player) {
  _SND_PLAYER_LOCK();
  uint32_t request = player->request;
  sys_iostream_t *next = player->next;
  uint32_t ms = player->seek_ms;
  float gain = player->gain;
  player->request = 0;
  player->next = NULL;
  sys_atomic_set(&player->requested, 0);
  _SND_PLAYER_UNLOCK();

  if (request & _SND_PLAYER_GAIN) {
    player->voice_gain = gain;
    snd_voice_set_gain(player->voice, gain);
  }
  if (request & _SND_PLAYER_STOP) {
    _snd_player_close(&player->action_source);
    player->action = _snd_player_stop;
  }
  if (request & _SND_PLAYER_PLAY) {
    _snd_player_close(&player->action_source);
    player->action_source = next;
    player->action = _snd_player_play;
  } else if ((request & _SND_PLAYER_SEEK) &&
             player->action == _snd_player_none) {
    player->action = _snd_player_seek;
    player->action_ms = ms;
  }
  uint32_t state = sys_atomic_get(&player->state);
  if ((request & _SND_PLAYER_PAUSE) && state == snd_player_playing) {
    sys_atomic_set(&player->state, snd_player_paused);
    snd_voice_stop(player->voice);
  }
  if ((request & _SND_PLAYER_RESUME) && state == snd_player_paused) {
    sys_atomic_set(&player->state, snd_player_playing);
    if (!player->starting && player->action == _snd_player_none) {
      snd_voice_start(player->voice);
    }
  }
}

// What an event does
static void _snd_player_step(snd_player_t *player) {
  _snd_player_take(player);

  // Once its voice has faded out
  if (player->action != _snd_player_none) {
    if (snd_voice_playing(player->voice)) {
      snd_voice_stop(player->voice);
    } else {
      _snd_player_act(player);
    }
  }

  // Played to its end: all decoded, and nothing left in the stream
  uint32_t state = sys_atomic_get(&player->state);
  snd_stream_t *stream = player->stream;
  if (sys_atomic_get(&player->drained) != 0) {
    sys_atomic_set(&player->drained, 0);
    if (player->decoded && player->action == _snd_player_none &&
        state != snd_player_stopped && stream != NULL &&
        sys_atomic_get(&stream->head) == sys_atomic_get(&stream->tail)) {
      _snd_player_close(&player->source);
      sys_atomic_set(&player->state, snd_player_stopped);
      state = snd_player_stopped;
      if (player->callback != NULL) {
        player->callback(player, snd_player_ended, player->user);
      }
    }
  }
  // Or not an MP3
  if (player->decoded && !player->known && state != snd_player_stopped) {
    _snd_player_close(&player->source);
    sys_atomic_set(&player->state, snd_player_stopped);
    state = snd_player_stopped;
    if (player->callback != NULL) {
      player->callback(player, snd_player_failed, player->user);
    }
  }

  // An MP3 frame at most, from its source
  bool decoding = state != snd_player_stopped &&
                  player->action == _snd_player_none && !player->decoded;
  if (decoding &&
      (stream == NULL || snd_stream_room(stream) >= _SND_PLAYER_MOST)) {
    if (player->data_pos == player->data_len && !player->read) {
      player->data_pos = 0;
      player->data_len = sys_iostream_read(player->source,
                                           (char *)player->data,
                                           sizeof(player->data));
      player->read = player->data_len == 0;
    }
    if (player->data_pos < player->data_len) {
      player->data_pos +=
          snd_mp3_write(player->mp3, player->data + player->data_pos,
                        player->data_len - player->data_pos);
    } else if (player->read) {
      snd_mp3_write(player->mp3, NULL, 0);
    }
  }

  // Its voice started, once there's enough to play
  stream = player->stream;
  if (player->starting && stream != NULL &&
      player->action == _snd_player_none &&
      sys_atomic_get(&player->state) == snd_player_playing &&
      (_SND_PLAYER_HELD - snd_stream_room(stream) >= _SND_PLAYER_START ||
       player->decoded)) {
    player->starting = false;
    snd_voice_start(player->voice);
  }

  if (player->gone != NULL && snd_stream_deinit(player->gone)) {
    player->gone = NULL;
  }
  sys_atomic_set(&player->underruns, snd_stream_underruns(stream));
  uint32_t wants = 0;
  if (player->action != _snd_player_none) {
    wants |= _SND_PLAYER_QUIET;
  }
  if (sys_atomic_get(&player->state) != snd_player_stopped &&
      player->action == _snd_player_none && !player->decoded) {
    wants |= _SND_PLAYER_ROOM;
  }
  sys_atomic_set(&player->wants, wants);
}

// Whether the caller can ask something of it
static bool _snd_player_alive(const snd_player_t *player) {
  return player != NULL &&
         sys_atomic_get(&player->used) == _SND_PLAYER_USED;
}

// Asks something of it: set, and others cleared
static void _snd_player_ask(snd_player_t *player, uint32_t set,
                            uint32_t clear) {
  player->request = (player->request & ~clear) | set;
  sys_atomic_set(&player->requested, 1);
}

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

snd_player_t *snd_player_init(sys_event_queue_t *queue, snd_mixer_t *mixer,
                              snd_player_callback_t callback, void *user) {
  if (queue == NULL || mixer == NULL) {
    return NULL;
  }
  for (size_t i = 0; i < SND_PLAYER_POOL_CAPACITY; i++) {
    snd_player_t *player = &_snd_player_pool[i];
    uint32_t expected = _SND_PLAYER_FREE;
    if (!sys_atomic_compare_swap(&player->used, &expected,
                                 _SND_PLAYER_CHANGING)) {
      continue;
    }
    // An event from before it was freed is let alone while it's changing
    while (sys_atomic_get(&player->pumping) != 0) {
      sys_sleep_ms(1);
    }
    snd_mp3_t *mp3 = snd_mp3_init(_snd_player_decoded, player);
    if (mp3 == NULL) {
      sys_atomic_set(&player->used, _SND_PLAYER_FREE);
      return NULL;
    }
    // Everything but its slot's flags
    memset((uint8_t *)player + offsetof(snd_player_t, queue), 0,
           sizeof(snd_player_t) - offsetof(snd_player_t, queue));
    sys_atomic_set(&player->posted, 0);
    player->queue = queue;
    player->mixer = mixer;
    player->callback = callback;
    player->user = user;
    player->mp3 = mp3;
    player->voice_gain = 1.0f;
    sys_atomic_set(&player->used, _SND_PLAYER_USED);
    return player;
  }
  return NULL;
}

void snd_player_deinit(snd_player_t *player) {
  uint32_t expected = _SND_PLAYER_USED;
  if (player == NULL ||
      !sys_atomic_compare_swap(&player->used, &expected,
                               _SND_PLAYER_CHANGING)) {
    return;
  }
  // An event that's started sees it changing, or is waited for
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  while (sys_atomic_get(&player->pumping) != 0) {
    sys_sleep_ms(1);
  }
  snd_voice_deinit(player->voice);
  _snd_player_close(&player->source);
  _snd_player_close(&player->action_source);
  _SND_PLAYER_LOCK();
  sys_iostream_t *next = player->next;
  player->next = NULL;
  _SND_PLAYER_UNLOCK();
  _snd_player_close(&next);
  snd_mp3_deinit(player->mp3);
  // Once the mixer's let go of them
  while (!snd_stream_deinit(player->stream) ||
         !snd_stream_deinit(player->gone)) {
    sys_sleep_ms(1);
    if (snd_stream_deinit(player->stream)) {
      player->stream = NULL;
    }
    if (snd_stream_deinit(player->gone)) {
      player->gone = NULL;
    }
  }
  sys_atomic_set(&player->used, _SND_PLAYER_FREE);
}

///////////////////////////////////////////////////////////////////////////////
// PLAYING

bool snd_player_play(snd_player_t *player, sys_iostream_t *source) {
  if (!_snd_player_alive(player) || source == NULL) {
    if (source != NULL) {
      sys_iostream_close(source);
    }
    return false;
  }
  _SND_PLAYER_LOCK();
  sys_iostream_t *superseded = player->next;
  player->next = source;
  _snd_player_ask(player, _SND_PLAYER_PLAY,
                  _SND_PLAYER_STOP | _SND_PLAYER_SEEK | _SND_PLAYER_PAUSE |
                      _SND_PLAYER_RESUME);
  sys_atomic_set(&player->state, snd_player_playing);
  _SND_PLAYER_UNLOCK();
  if (superseded != NULL) {
    sys_iostream_close(superseded);
  }
  _snd_player_post(player);
  return true;
}

void snd_player_pause(snd_player_t *player) {
  if (!_snd_player_alive(player)) {
    return;
  }
  _SND_PLAYER_LOCK();
  _snd_player_ask(player, _SND_PLAYER_PAUSE, _SND_PLAYER_RESUME);
  _SND_PLAYER_UNLOCK();
  _snd_player_post(player);
}

void snd_player_resume(snd_player_t *player) {
  if (!_snd_player_alive(player)) {
    return;
  }
  _SND_PLAYER_LOCK();
  _snd_player_ask(player, _SND_PLAYER_RESUME, _SND_PLAYER_PAUSE);
  _SND_PLAYER_UNLOCK();
  _snd_player_post(player);
}

void snd_player_stop(snd_player_t *player) {
  if (!_snd_player_alive(player)) {
    return;
  }
  _SND_PLAYER_LOCK();
  sys_iostream_t *superseded = player->next;
  player->next = NULL;
  _snd_player_ask(player, _SND_PLAYER_STOP,
                  _SND_PLAYER_PLAY | _SND_PLAYER_SEEK | _SND_PLAYER_PAUSE |
                      _SND_PLAYER_RESUME);
  sys_atomic_set(&player->state, snd_player_stopped);
  _SND_PLAYER_UNLOCK();
  if (superseded != NULL) {
    sys_iostream_close(superseded);
  }
  _snd_player_post(player);
}

bool snd_player_seek(snd_player_t *player, uint32_t ms) {
  if (!_snd_player_alive(player) ||
      sys_atomic_get(&player->state) == snd_player_stopped) {
    return false;
  }
  _SND_PLAYER_LOCK();
  player->seek_ms = ms;
  _snd_player_ask(player, _SND_PLAYER_SEEK, 0);
  _SND_PLAYER_UNLOCK();
  _snd_player_post(player);
  return true;
}

bool snd_player_set_gain(snd_player_t *player, float gain) {
  // Written so that NaN's refused too
  if (!_snd_player_alive(player) || !(gain >= 0.0f && gain <= 1.0f)) {
    return false;
  }
  _SND_PLAYER_LOCK();
  player->gain = gain;
  _snd_player_ask(player, _SND_PLAYER_GAIN, 0);
  _SND_PLAYER_UNLOCK();
  _snd_player_post(player);
  return true;
}

///////////////////////////////////////////////////////////////////////////////
// STATE

snd_player_state_t snd_player_state(const snd_player_t *player) {
  return _snd_player_alive(player)
             ? (snd_player_state_t)sys_atomic_get(&player->state)
             : snd_player_stopped;
}

uint32_t snd_player_position_ms(const snd_player_t *player) {
  if (!_snd_player_alive(player)) {
    return 0;
  }
  const snd_stream_t *stream = player->stream;
  uint32_t rate = sys_atomic_get(&player->rate);
  if (stream == NULL || rate == 0) {
    return 0;
  }
  // Before the mixer's cleared it, its tail's before where it's cleared to
  uint32_t played =
      sys_atomic_get(&stream->tail) - sys_atomic_get(&player->base_tail);
  if ((int32_t)played < 0) {
    played = 0;
  }
  uint64_t frame = (uint64_t)sys_atomic_get(&player->base_frame) + played;
  return (uint32_t)(frame * 1000u / rate);
}

uint32_t snd_player_duration_ms(const snd_player_t *player) {
  return _snd_player_alive(player) ? sys_atomic_get(&player->duration_ms) : 0;
}

uint32_t snd_player_underruns(const snd_player_t *player) {
  return _snd_player_alive(player) ? sys_atomic_get(&player->underruns) : 0;
}

///////////////////////////////////////////////////////////////////////////////
// EVENTS

bool snd_player_event_owned(sys_event_t event) {
  // Compare addresses as integers, as they may not point into the same object
  uintptr_t start = (uintptr_t)_snd_player_pool;
  uintptr_t at = (uintptr_t)event;
  return event != NULL && at >= start &&
         at - start < sizeof(_snd_player_pool) &&
         (at - start) % sizeof(snd_player_t) == 0;
}

bool snd_player_pump(sys_event_t event) {
  if (!snd_player_event_owned(event)) {
    return false;
  }
  snd_player_t *player = (snd_player_t *)event;
  uint32_t expected = 0;
  if (!sys_atomic_compare_swap(&player->pumping, &expected, 1)) {
    return false;
  }
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  if (sys_atomic_get(&player->used) != _SND_PLAYER_USED) {
    sys_atomic_set(&player->pumping, 0);
    return false;
  }
  _snd_player_step(player);

  // Then another, if there's more to do
  sys_atomic_set(&player->pumping, 0);
  sys_atomic_set(&player->posted, 0);
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  if (_snd_player_work(player)) {
    _snd_player_post(player);
  }
  return true;
}

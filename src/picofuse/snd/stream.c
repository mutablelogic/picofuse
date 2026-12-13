#include "private.h"
#include <picofuse/sys.h>
#include <string.h>

// A stream's ring, written by one thread at a time and read by the mixer (see
// mixer.c), lock-free: each side publishes its count after the frames it's
// written or taken, so the other sees them whole.

#define _SND_STREAM_MAX (1u << 20) // frames held, at most

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

snd_stream_t *snd_stream_init(uint32_t rate, uint8_t channels, size_t frames) {
  if (rate == 0 || channels < 1 || channels > 2 || frames == 0 ||
      frames > _SND_STREAM_MAX) {
    return NULL;
  }
  size_t size = 1;
  while (size < frames) {
    size <<= 1;
  }
  snd_stream_t *stream =
      sys_malloc(sizeof(snd_stream_t) + size * channels * sizeof(int16_t));
  if (stream == NULL) {
    return NULL;
  }
  memset(stream, 0, sizeof(snd_stream_t));
  stream->rate = rate;
  stream->channels = channels;
  stream->mask = (uint32_t)size - 1u;
  return stream;
}

bool snd_stream_deinit(snd_stream_t *stream) {
  if (stream == NULL) {
    return true;
  }
  if (sys_atomic_get(&stream->voice) != 0) {
    return false;
  }
  sys_free(stream);
  return true;
}

///////////////////////////////////////////////////////////////////////////////
// WRITING

size_t snd_stream_write(snd_stream_t *stream, const int16_t *frames, size_t n) {
  if (stream == NULL) {
    return 0;
  }
  if (frames == NULL) {
    sys_atomic_set(&stream->ended, 1);
    return 0;
  }
  size_t room = snd_stream_room(stream);
  n = n < room ? n : room;
  if (n == 0) {
    return 0;
  }
  // A new start, after an end
  sys_atomic_set(&stream->ended, 0);

  // In up to two parts, around the ring's end
  uint32_t head = sys_atomic_get(&stream->head);
  size_t at = head & stream->mask;
  size_t first = stream->mask + 1u - at;
  first = first < n ? first : n;
  size_t frame = stream->channels * sizeof(int16_t);
  memcpy(stream->frames + at * stream->channels, frames, first * frame);
  memcpy(stream->frames, frames + first * stream->channels,
         (n - first) * frame);
  sys_atomic_set(&stream->head, head + (uint32_t)n);
  return n;
}

void snd_stream_clear(snd_stream_t *stream) {
  if (stream == NULL) {
    return;
  }
  // Its end first, so the mixer doesn't stop at it before the frames after
  sys_atomic_set(&stream->ended, 0);
  sys_atomic_set(&stream->skip_to, sys_atomic_get(&stream->head));
  sys_atomic_set(&stream->skips, sys_atomic_get(&stream->skips) + 1u);
}

bool snd_stream_set_callback(snd_stream_t *stream,
                             snd_stream_callback_t callback, void *user) {
  if (stream == NULL || sys_atomic_get(&stream->voice) != 0) {
    return false;
  }
  stream->callback = callback;
  stream->user = user;
  return true;
}

size_t snd_stream_room(const snd_stream_t *stream) {
  if (stream == NULL) {
    return 0;
  }
  uint32_t held =
      sys_atomic_get(&stream->head) - sys_atomic_get(&stream->tail);
  return stream->mask + 1u - held;
}

uint32_t snd_stream_underruns(const snd_stream_t *stream) {
  return stream != NULL ? sys_atomic_get(&stream->underruns) : 0;
}

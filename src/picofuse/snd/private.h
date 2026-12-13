#pragma once
#include <picofuse/snd.h>
#include <picofuse/sys.h>
#include <stdbool.h>

// A stream's ring: head and tail count frames written and taken, wrapping,
// so what's held is head - tail, and a frame's at its count & mask. The
// writer's is head, the mixer's tail, each published after its frames
struct snd_stream_t {
  uint32_t rate;
  uint8_t channels;
  uint32_t mask;          // frames held at most, less 1: a power of 2, less 1
  sys_atomic_t head;      // frames written
  sys_atomic_t tail;      // frames taken
  sys_atomic_t ended;     // written to its end
  sys_atomic_t voice;     // a voice has it
  sys_atomic_t underruns; // the mixer's
  sys_atomic_t skip_to;   // a clear: the head it drops frames up to
  sys_atomic_t skips;     // clears asked for
  uint32_t skipped;       // clears the mixer's done
  snd_stream_callback_t callback;
  void *user;
  int16_t frames[];       // mask + 1 frames
};

// The config's channels and frames, with their defaults: false if they're
// wrong, or there's no rate
static inline bool _snd_config(const snd_config_t *config, uint8_t *channels,
                               size_t *frames) {
  if (config == NULL || config->rate == 0) {
    return false;
  }
  *channels = config->channels != 0 ? config->channels : 2u;
  *frames = config->frames != 0 ? config->frames : SND_DEFAULT_FRAMES;
  return *channels <= 2u;
}

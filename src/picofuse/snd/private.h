#pragma once
#include <picofuse/snd.h>
#include <stdbool.h>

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

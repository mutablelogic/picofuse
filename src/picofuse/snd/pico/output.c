#include "../private.h"
#include <picofuse/hw.h>
#include <picofuse/sys.h>
#include <string.h>

// Out through I2S: hw_i2s's frames are 32 bits, the left sample in the bottom
// half and the right in the top, so on a little-endian chip they're already
// stereo samples, left then right. Mono's filled into their first half, then
// spread to both channels. Outputs come from a static pool.

///////////////////////////////////////////////////////////////////////////////
// TYPES

struct snd_output_t {
  sys_atomic_t used;
  hw_i2s_t *i2s;
  uint8_t channels;
  snd_output_callback_t callback;
  void *userdata;
};

///////////////////////////////////////////////////////////////////////////////
// GLOBALS

static snd_output_t _snd_output_pool[SND_OUTPUT_CAPACITY];

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

static snd_output_t *_snd_output_alloc(void) {
  for (size_t i = 0; i < SND_OUTPUT_CAPACITY; i++) {
    uint32_t expected = 0;
    if (sys_atomic_compare_swap(&_snd_output_pool[i].used, &expected, 1)) {
      return &_snd_output_pool[i];
    }
  }
  return NULL;
}

static void _snd_output_fill(hw_i2s_t *i2s, uint32_t *frames, size_t count,
                             void *userdata) {
  // The first can come before hw_i2s_init_out() has returned it
  snd_output_t *output = userdata;
  output->i2s = i2s;
  int16_t *samples = (int16_t *)frames;
  memset(frames, 0, count * sizeof(uint32_t));
  output->callback(output, samples, count, output->userdata);

  // From the end down, so each sample's read before its frame's written
  if (output->channels == 1) {
    for (size_t i = count; i-- > 0;) {
      uint32_t sample = (uint16_t)samples[i];
      frames[i] = sample | sample << 16;
    }
  }
}

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

snd_output_t *snd_output_init(const snd_config_t *config,
                              snd_output_callback_t callback, void *userdata) {
  // No default device: there's snd_output_init_i2s()
  (void)config;
  (void)callback;
  (void)userdata;
  return NULL;
}

snd_output_t *snd_output_init_i2s(hw_gpio_t *data, hw_gpio_t *bclk,
                                  hw_gpio_t *lrclk, const snd_config_t *config,
                                  snd_output_callback_t callback,
                                  void *userdata) {
  uint8_t channels;
  size_t frames;
  if (callback == NULL || !_snd_config(config, &channels, &frames)) {
    return NULL;
  }
  snd_output_t *output = _snd_output_alloc();
  if (output == NULL) {
    return NULL;
  }
  output->channels = channels;
  output->callback = callback;
  output->userdata = userdata;
  hw_i2s_config_t i2s_config = {.rate = config->rate, .frames = frames};
  output->i2s =
      hw_i2s_init_out(data, bclk, lrclk, &i2s_config, _snd_output_fill, output);
  if (output->i2s == NULL) {
    sys_atomic_set(&output->used, 0);
    return NULL;
  }
  return output;
}

void snd_output_deinit(snd_output_t *output) {
  if (output == NULL || output->i2s == NULL) {
    return;
  }
  hw_i2s_deinit(output->i2s);
  output->i2s = NULL;
  sys_atomic_set(&output->used, 0);
}

///////////////////////////////////////////////////////////////////////////////
// PROPERTIES

uint32_t snd_output_rate(const snd_output_t *output) {
  return output != NULL ? hw_i2s_rate(output->i2s) : 0;
}

uint8_t snd_output_channels(const snd_output_t *output) {
  return output != NULL ? output->channels : 0;
}

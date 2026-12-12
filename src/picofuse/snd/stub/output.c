#include <picofuse/snd.h>

// No sound on this build: SDL3 wasn't found, or PICOFUSE_SDL is off

snd_output_t *snd_output_init(const snd_config_t *config,
                              snd_output_callback_t callback, void *userdata) {
  (void)config;
  (void)callback;
  (void)userdata;
  return NULL;
}

snd_output_t *snd_output_init_i2s(hw_gpio_t *data, hw_gpio_t *bclk,
                                  hw_gpio_t *lrclk, const snd_config_t *config,
                                  snd_output_callback_t callback,
                                  void *userdata) {
  (void)data;
  (void)bclk;
  (void)lrclk;
  (void)config;
  (void)callback;
  (void)userdata;
  return NULL;
}

void snd_output_deinit(snd_output_t *output) { (void)output; }

uint32_t snd_output_rate(const snd_output_t *output) {
  (void)output;
  return 0;
}

uint8_t snd_output_channels(const snd_output_t *output) {
  (void)output;
  return 0;
}

#include <picofuse/hw.h>
#include <stddef.h>

// No I2S on this platform: nothing initializes. On Linux, an I2S DAC is a
// sound card, through the snd module

hw_i2s_t *hw_i2s_init_out(hw_gpio_t *data, hw_gpio_t *bclk, hw_gpio_t *lrclk,
                          const hw_i2s_config_t *config, hw_i2s_callback_t callback,
                          void *userdata) {
  (void)data;
  (void)bclk;
  (void)lrclk;
  (void)config;
  (void)callback;
  (void)userdata;
  return NULL;
}

void hw_i2s_deinit(hw_i2s_t *i2s) { (void)i2s; }

uint32_t hw_i2s_rate(const hw_i2s_t *i2s) {
  (void)i2s;
  return 0;
}

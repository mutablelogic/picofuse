#include <picofuse/dev/pimoroni/presto.h>
#include <stddef.h>

// The Presto everywhere but the pimoroni_presto board, where there's no Presto

hw_block_t *dev_presto_sdcard_init(void) {
  return NULL;
}

void dev_presto_sdcard_deinit(hw_block_t *sdcard) {
  (void)sdcard;
}

dev_presto_t *dev_presto_init(const dev_presto_config_t *config) {
  (void)config;
  return NULL;
}

void dev_presto_deinit(dev_presto_t *presto) {
  (void)presto;
}

pix_display_t *dev_presto_display(dev_presto_t *presto) {
  (void)presto;
  return NULL;
}

hw_led_t *dev_presto_backlight(dev_presto_t *presto) {
  (void)presto;
  return NULL;
}

hw_buzzer_t *dev_presto_buzzer(dev_presto_t *presto) {
  (void)presto;
  return NULL;
}

hid_device_t *dev_presto_register_hid(dev_presto_t *presto, hid_t *instance, void *userdata) {
  (void)presto;
  (void)instance;
  (void)userdata;
  return NULL;
}

#include <picofuse/dev/pimoroni/presto.h>
#include <stddef.h>

// The Presto everywhere but the pimoroni_presto board, where there's no Presto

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

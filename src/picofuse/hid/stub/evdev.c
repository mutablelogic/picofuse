#include <picofuse/hid.h>

// evdev is Linux's
hid_device_t *hid_register_evdev(hid_t *instance, const char *path,
                                const hid_evdev_config_t *config, void *userdata) {
  (void)instance;
  (void)path;
  (void)config;
  (void)userdata;
  return NULL;
}

#include <picofuse/hid.h>

// evdev is Linux's
hid_device_t *hid_register_evdev(hid_t *instance, const char *path, void *userdata) {
  (void)instance;
  (void)path;
  (void)userdata;
  return NULL;
}

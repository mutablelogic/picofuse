#include <picofuse/hw.h>

// No block devices by path without a filesystem of devices

hw_block_t *hw_block_init_device(const char *path, bool write) {
  (void)path;
  (void)write;
  return NULL;
}

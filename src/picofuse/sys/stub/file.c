#include <picofuse/sys.h>

// There are no files on a Pico
sys_iostream_t *sys_file_open(const char *path, sys_iostream_event_t mode) {
  (void)path;
  (void)mode;
  return NULL;
}

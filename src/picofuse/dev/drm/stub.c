#include <picofuse/dev/drm.h>
#include <picofuse/sys.h>

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

/** Stub implementation: DRM is Linux's - no DRM display backend on this build. */
pix_display_t *dev_drm_init(const char *device, uint16_t rotation) {
  (void)device;
  (void)rotation;
  sys_debugf("drm", "dev_drm_init: DRM backend not available on this build");
  return NULL;
}

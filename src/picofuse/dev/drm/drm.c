#include "../../pix/private.h"
#include <drm/drm.h>
#include <drm/drm_fourcc.h>
#include <drm/drm_mode.h>
#include <errno.h>
#include <fcntl.h>
#include <picofuse/dev/drm.h>
#include <picofuse/sys.h>
#include <poll.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

// A display on Linux's DRM/KMS, with only the kernel's own headers: two dumb
// buffers, which are flipped between at the display's refresh, and a bitmap
// in ordinary memory which is drawn into, as the dumb buffers aren't cached,
// so reading them is slow. A redraw copies the area which changed into the
// buffer which isn't on screen, with the area which that buffer missed last
// time, and flips to it.

///////////////////////////////////////////////////////////////////////////////
// CONSTANTS

#define DEV_DRM_DEFAULT_DEVICE "/dev/dri/card0"

// What a connector reports when something's plugged into it
#define DEV_DRM_CONNECTED 1

// The most connectors which a CRTC can show the same screen on, which are all
// shown again at the end
#define DEV_DRM_MAX_CONNECTORS 8

// How long deinitializing waits for a flip which is pending, which finishes at
// the next refresh
#define DEV_DRM_FLIP_TIMEOUT_MS 200

///////////////////////////////////////////////////////////////////////////////
// TYPES

typedef struct {
  uint32_t fb_id;  // what a page flip swaps to
  uint32_t handle; // the kernel's buffer object
  uint32_t pitch;  // bytes per row, which the kernel can pad
  uint64_t size;
  uint8_t *pixels; // mapped into memory, or NULL
} _dev_drm_buf_t;

typedef struct {
  int fd;
  uint32_t crtc_id;
  uint32_t connector_id;
  struct drm_mode_modeinfo mode;
  // What was on screen, and every connector it was on, to show again at the end
  struct drm_mode_crtc saved;
  bool have_saved;
  uint32_t saved_connectors[DEV_DRM_MAX_CONNECTORS];
  uint32_t count_saved_connectors;

  _dev_drm_buf_t buf[2];
  uint16_t rotation;    // degrees the picture's turned clockwise on the screen
  int front;            // the buffer on screen
  bool flip_pending;    // flipped to the other, until the flip has finished
  bool present_pending; // the other is ready, but couldn't be flipped to yet

  // What's drawn into, the area of it which the buffer which isn't on screen
  // lacks, and the area which the buffer on screen lacks, which is what's been
  // drawn since it was flipped to
  uint8_t *shadow;
  size_t shadow_stride;
  pix_point_t missed_origin;
  pix_size_t missed_size;
  pix_point_t stale_origin;
  pix_size_t stale_size;
} _dev_drm_t;

// The display's own context only points to the state, which doesn't fit in it
typedef struct {
  _dev_drm_t *drm;
} _dev_drm_ctx_t;

_Static_assert(sizeof(_dev_drm_ctx_t) <= PIX_DISPLAY_CONTEXT_SIZE,
               "_dev_drm_ctx_t exceeds PIX_DISPLAY_CONTEXT_SIZE");

///////////////////////////////////////////////////////////////////////////////
// OPS DECLARATIONS

static pix_bitmap_t *_dev_drm_lock(pix_display_t *display);
static void _dev_drm_unlock(pix_display_t *display);
static bool _dev_drm_poll(pix_display_t *display);
static void _dev_drm_deinit(pix_display_t *display);

static const pix_display_ops_t _dev_drm_ops = {
    .lock = _dev_drm_lock,
    .unlock = _dev_drm_unlock,
    .poll = _dev_drm_poll,
    .deinit = _dev_drm_deinit,
};

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

// An ioctl, tried again when a signal interrupts it
static int _dev_drm_ioctl(int fd, unsigned long request, void *arg) {
  int ret;
  do {
    ret = ioctl(fd, request, arg);
  } while (ret == -1 && (errno == EINTR || errno == EAGAIN));
  return ret;
}

// The smallest rectangle which covers both, where an empty one covers nothing
static void _dev_drm_union(pix_point_t *origin, pix_size_t *size,
                           pix_point_t other_origin, pix_size_t other_size) {
  if (other_size.w == 0 || other_size.h == 0) {
    return;
  }
  if (size->w == 0 || size->h == 0) {
    *origin = other_origin;
    *size = other_size;
    return;
  }
  int32_t left = origin->x < other_origin.x ? origin->x : other_origin.x;
  int32_t top = origin->y < other_origin.y ? origin->y : other_origin.y;
  int32_t right = origin->x + size->w;
  int32_t bottom = origin->y + size->h;
  int32_t other_right = other_origin.x + other_size.w;
  int32_t other_bottom = other_origin.y + other_size.h;
  right = right > other_right ? right : other_right;
  bottom = bottom > other_bottom ? bottom : other_bottom;
  *origin = (pix_point_t){.x = (int16_t)left, .y = (int16_t)top};
  *size = (pix_size_t){.w = (uint16_t)(right - left), .h = (uint16_t)(bottom - top)};
}

// Makes a buffer of the mode's size, as a framebuffer which can be scanned
// out, and maps it into memory. The kernel zeroes it, which is black.
static bool _dev_drm_buf_init(_dev_drm_t *drm, _dev_drm_buf_t *buf) {
  struct drm_mode_create_dumb create = {
      .width = drm->mode.hdisplay, .height = drm->mode.vdisplay, .bpp = 32};
  if (_dev_drm_ioctl(drm->fd, DRM_IOCTL_MODE_CREATE_DUMB, &create) != 0) {
    sys_debugf("drm", "_dev_drm_buf_init: CREATE_DUMB failed: %s", strerror(errno));
    return false;
  }
  buf->handle = create.handle;
  buf->pitch = create.pitch;
  buf->size = create.size;

  struct drm_mode_fb_cmd2 fb = {
      .width = drm->mode.hdisplay,
      .height = drm->mode.vdisplay,
      .pixel_format = DRM_FORMAT_XRGB8888,
      .handles = {buf->handle},
      .pitches = {buf->pitch},
  };
  if (_dev_drm_ioctl(drm->fd, DRM_IOCTL_MODE_ADDFB2, &fb) != 0) {
    sys_debugf("drm", "_dev_drm_buf_init: ADDFB2 failed: %s", strerror(errno));
    return false;
  }
  buf->fb_id = fb.fb_id;

  struct drm_mode_map_dumb map = {.handle = buf->handle};
  if (_dev_drm_ioctl(drm->fd, DRM_IOCTL_MODE_MAP_DUMB, &map) != 0) {
    sys_debugf("drm", "_dev_drm_buf_init: MAP_DUMB failed: %s", strerror(errno));
    return false;
  }
  void *pixels = mmap(NULL, (size_t)buf->size, PROT_READ | PROT_WRITE, MAP_SHARED,
                      drm->fd, (off_t)map.offset);
  if (pixels == MAP_FAILED) {
    sys_debugf("drm", "_dev_drm_buf_init: mmap failed: %s", strerror(errno));
    return false;
  }
  buf->pixels = pixels;
  return true;
}

// Releases whatever of a buffer was made
static void _dev_drm_buf_deinit(_dev_drm_t *drm, _dev_drm_buf_t *buf) {
  if (buf->pixels != NULL) {
    munmap(buf->pixels, (size_t)buf->size);
    buf->pixels = NULL;
  }
  if (buf->fb_id != 0) {
    uint32_t fb_id = buf->fb_id;
    _dev_drm_ioctl(drm->fd, DRM_IOCTL_MODE_RMFB, &fb_id);
    buf->fb_id = 0;
  }
  if (buf->handle != 0) {
    struct drm_mode_destroy_dumb destroy = {.handle = buf->handle};
    _dev_drm_ioctl(drm->fd, DRM_IOCTL_MODE_DESTROY_DUMB, &destroy);
    buf->handle = 0;
  }
}

// Reads the events which are waiting, waiting for them for up to timeout_ms,
// and clears flip_pending if a flip has finished
static void _dev_drm_read_events(_dev_drm_t *drm, int timeout_ms) {
  struct pollfd pfd = {.fd = drm->fd, .events = POLLIN};
  if (poll(&pfd, 1, timeout_ms) <= 0 || (pfd.revents & POLLIN) == 0) {
    return;
  }
  char events[1024];
  ssize_t n = read(drm->fd, events, sizeof(events));
  for (ssize_t i = 0; n > 0 && i + (ssize_t)sizeof(struct drm_event) <= n;) {
    struct drm_event event;
    memcpy(&event, events + i, sizeof(event));
    if (event.length < sizeof(event)) {
      break;
    }
    if (event.type == DRM_EVENT_FLIP_COMPLETE) {
      drm->flip_pending = false;
    }
    i += event.length;
  }
}

// Finds the first connected connector with a mode, its preferred mode, and a
// CRTC which can drive it
static bool _dev_drm_find(_dev_drm_t *drm) {
  struct drm_mode_card_res res = {0};
  if (_dev_drm_ioctl(drm->fd, DRM_IOCTL_MODE_GETRESOURCES, &res) != 0) {
    sys_debugf("drm", "_dev_drm_find: GETRESOURCES failed: %s", strerror(errno));
    return false;
  }
  uint32_t count_connectors = res.count_connectors;
  uint32_t count_crtcs = res.count_crtcs;
  uint32_t *connectors = sys_calloc(count_connectors + 1, sizeof(uint32_t));
  uint32_t *crtcs = sys_calloc(count_crtcs + 1, sizeof(uint32_t));
  bool found = false;
  if (connectors == NULL || crtcs == NULL) {
    goto done;
  }
  res = (struct drm_mode_card_res){
      .connector_id_ptr = (uint64_t)(uintptr_t)connectors,
      .crtc_id_ptr = (uint64_t)(uintptr_t)crtcs,
      .count_connectors = count_connectors,
      .count_crtcs = count_crtcs,
  };
  if (_dev_drm_ioctl(drm->fd, DRM_IOCTL_MODE_GETRESOURCES, &res) != 0) {
    goto done;
  }

  for (uint32_t i = 0; i < count_connectors && !found; i++) {
    // Its counts first, and then its modes and encoders
    struct drm_mode_get_connector conn = {.connector_id = connectors[i]};
    if (_dev_drm_ioctl(drm->fd, DRM_IOCTL_MODE_GETCONNECTOR, &conn) != 0 ||
        conn.connection != DEV_DRM_CONNECTED || conn.count_modes == 0) {
      continue;
    }
    uint32_t count_modes = conn.count_modes;
    uint32_t count_encoders = conn.count_encoders;
    struct drm_mode_modeinfo *modes = sys_calloc(count_modes, sizeof(*modes));
    uint32_t *encoders = sys_calloc(count_encoders + 1, sizeof(uint32_t));
    if (modes != NULL && encoders != NULL) {
      conn = (struct drm_mode_get_connector){
          .connector_id = connectors[i],
          .modes_ptr = (uint64_t)(uintptr_t)modes,
          .count_modes = count_modes,
          .encoders_ptr = (uint64_t)(uintptr_t)encoders,
          .count_encoders = count_encoders,
      };
      if (_dev_drm_ioctl(drm->fd, DRM_IOCTL_MODE_GETCONNECTOR, &conn) == 0 &&
          conn.count_modes > 0) {
        // The preferred mode, or else the first
        uint32_t m = 0;
        for (uint32_t j = 0; j < count_modes && j < conn.count_modes; j++) {
          if (modes[j].type & DRM_MODE_TYPE_PREFERRED) {
            m = j;
            break;
          }
        }

        // The encoder's CRTC, or else the first CRTC one of its encoders can use
        uint32_t crtc_id = 0;
        if (conn.encoder_id != 0) {
          struct drm_mode_get_encoder enc = {.encoder_id = conn.encoder_id};
          if (_dev_drm_ioctl(drm->fd, DRM_IOCTL_MODE_GETENCODER, &enc) == 0) {
            crtc_id = enc.crtc_id;
          }
        }
        for (uint32_t e = 0; crtc_id == 0 && e < count_encoders; e++) {
          struct drm_mode_get_encoder enc = {.encoder_id = encoders[e]};
          if (_dev_drm_ioctl(drm->fd, DRM_IOCTL_MODE_GETENCODER, &enc) != 0) {
            continue;
          }
          for (uint32_t c = 0; c < count_crtcs && c < 32; c++) {
            if (enc.possible_crtcs & (1u << c)) {
              crtc_id = crtcs[c];
              break;
            }
          }
        }

        if (crtc_id != 0) {
          drm->connector_id = connectors[i];
          drm->crtc_id = crtc_id;
          drm->mode = modes[m];
          found = true;
        }
      }
    }
    sys_free(modes);
    sys_free(encoders);
  }

done:
  sys_free(connectors);
  sys_free(crtcs);
  return found;
}

// Saves every connector whose encoder is on the CRTC, which can be more than one
// showing the same screen, and returns whether there's any
static bool _dev_drm_save_connectors(_dev_drm_t *drm) {
  struct drm_mode_card_res res = {0};
  if (_dev_drm_ioctl(drm->fd, DRM_IOCTL_MODE_GETRESOURCES, &res) != 0) {
    return false;
  }
  uint32_t count = res.count_connectors;
  uint32_t *connectors = sys_calloc(count + 1, sizeof(uint32_t));
  if (connectors == NULL) {
    return false;
  }
  res = (struct drm_mode_card_res){.connector_id_ptr = (uint64_t)(uintptr_t)connectors,
                                   .count_connectors = count};
  drm->count_saved_connectors = 0;
  if (_dev_drm_ioctl(drm->fd, DRM_IOCTL_MODE_GETRESOURCES, &res) == 0) {
    for (uint32_t i = 0; i < count && i < res.count_connectors; i++) {
      struct drm_mode_get_connector conn = {.connector_id = connectors[i]};
      if (_dev_drm_ioctl(drm->fd, DRM_IOCTL_MODE_GETCONNECTOR, &conn) != 0 ||
          conn.encoder_id == 0) {
        continue;
      }
      struct drm_mode_get_encoder enc = {.encoder_id = conn.encoder_id};
      if (_dev_drm_ioctl(drm->fd, DRM_IOCTL_MODE_GETENCODER, &enc) == 0 &&
          enc.crtc_id == drm->crtc_id &&
          drm->count_saved_connectors < DEV_DRM_MAX_CONNECTORS) {
        drm->saved_connectors[drm->count_saved_connectors++] = connectors[i];
      }
    }
  }
  sys_free(connectors);
  return drm->count_saved_connectors > 0;
}

// Shows a framebuffer on the connector at the mode, or what was saved
static bool _dev_drm_set_crtc(_dev_drm_t *drm, uint32_t fb_id) {
  uint32_t connector_id = drm->connector_id;
  struct drm_mode_crtc crtc = {
      .set_connectors_ptr = (uint64_t)(uintptr_t)&connector_id,
      .count_connectors = 1,
      .crtc_id = drm->crtc_id,
      .fb_id = fb_id,
      .mode_valid = 1,
      .mode = drm->mode,
  };
  return _dev_drm_ioctl(drm->fd, DRM_IOCTL_MODE_SETCRTC, &crtc) == 0;
}

static void _dev_drm_free(_dev_drm_t *drm) {
  if (drm == NULL) {
    return;
  }
  if (drm->fd >= 0) {
    // A flip which is pending finishes at the next refresh
    uint64_t start = sys_timestamp_ms();
    while (drm->flip_pending && sys_timestamp_ms() - start < DEV_DRM_FLIP_TIMEOUT_MS) {
      _dev_drm_read_events(drm, 10);
    }

    // What was on screen before, such as the console
    if (drm->have_saved) {
      drm->saved.set_connectors_ptr = (uint64_t)(uintptr_t)drm->saved_connectors;
      drm->saved.count_connectors = drm->count_saved_connectors;
      _dev_drm_ioctl(drm->fd, DRM_IOCTL_MODE_SETCRTC, &drm->saved);
    }
    for (int i = 0; i < 2; i++) {
      _dev_drm_buf_deinit(drm, &drm->buf[i]);
    }
    _dev_drm_ioctl(drm->fd, DRM_IOCTL_DROP_MASTER, NULL);
    close(drm->fd);
  }
  sys_free(drm->shadow);
  sys_free(drm);
}

///////////////////////////////////////////////////////////////////////////////
// OPS

// The state, which is published under the display lock once it's made, or
// NULL before it is
static _dev_drm_t *_dev_drm_get(pix_display_t *display) {
  _PIX_DISPLAY_LOCK();
  _dev_drm_t *drm = ((_dev_drm_ctx_t *)_pix_display_context(display))->drm;
  _PIX_DISPLAY_UNLOCK();
  return drm;
}

// Flips to the buffer which isn't on screen, which has everything drawn. Once it
// has, the buffer which was on screen lacks what's been drawn since it was
// flipped to. If it can't, it's tried again when the display is polled.
static void _dev_drm_present(_dev_drm_t *drm) {
  int back = drm->front ^ 1;
  struct drm_mode_crtc_page_flip flip = {
      .crtc_id = drm->crtc_id,
      .fb_id = drm->buf[back].fb_id,
      .flags = DRM_MODE_PAGE_FLIP_EVENT,
      .user_data = (uint64_t)(uintptr_t)drm,
  };
  if (_dev_drm_ioctl(drm->fd, DRM_IOCTL_MODE_PAGE_FLIP, &flip) != 0) {
    sys_debugf("drm", "_dev_drm_present: PAGE_FLIP failed: %s", strerror(errno));
    drm->present_pending = true;
    return;
  }
  drm->present_pending = false;
  drm->flip_pending = true;
  drm->front = back;
  drm->missed_origin = drm->stale_origin;
  drm->missed_size = drm->stale_size;
  drm->stale_size = (pix_size_t){0};
}

// Drawn into the bitmap in ordinary memory, which keeps what's drawn
static pix_bitmap_t *_dev_drm_lock(pix_display_t *display) {
  _dev_drm_t *drm = _dev_drm_get(display);
  if (drm == NULL) {
    return NULL;
  }
  display->bitmap.data = drm->shadow;
  display->bitmap.stride = drm->shadow_stride;
  return &display->bitmap;
}

// Copies an area of the bitmap into a buffer, turned as it's shown: a point
// (x, y) of the bitmap is at (W-1-y, x) on a screen W wide and H high at 90,
// (W-1-x, H-1-y) at 180, and (y, H-1-x) at 270
static void _dev_drm_copy(_dev_drm_t *drm, _dev_drm_buf_t *buf, pix_point_t origin,
                          pix_size_t size) {
  uint32_t w = drm->mode.hdisplay, h = drm->mode.vdisplay;
  for (uint16_t dy = 0; dy < size.h; dy++) {
    uint32_t y = (uint32_t)(origin.y + dy);
    const uint8_t *in = drm->shadow + (size_t)y * drm->shadow_stride + (size_t)origin.x * 4;
    if (drm->rotation == 0) {
      memcpy(buf->pixels + (size_t)y * buf->pitch + (size_t)origin.x * 4, in, (size_t)size.w * 4);
      continue;
    }
    for (uint16_t dx = 0; dx < size.w; dx++, in += 4) {
      uint32_t x = (uint32_t)(origin.x + dx), px, py;
      switch (drm->rotation) {
      case 90:
        px = w - 1 - y;
        py = x;
        break;
      case 180:
        px = w - 1 - x;
        py = h - 1 - y;
        break;
      default: // 270
        px = y;
        py = h - 1 - x;
        break;
      }
      memcpy(buf->pixels + (size_t)py * buf->pitch + (size_t)px * 4, in, 4);
    }
  }
}

// Copies what was drawn, and what the buffer missed last time, into the buffer
// which isn't on screen, and flips to it
static void _dev_drm_unlock(pix_display_t *display) {
  _dev_drm_t *drm = _dev_drm_get(display);
  if (drm == NULL) {
    return;
  }
  int back = drm->front ^ 1;
  _dev_drm_buf_t *buf = &drm->buf[back];

  pix_point_t origin = drm->missed_origin;
  pix_size_t size = drm->missed_size;
  _dev_drm_union(&origin, &size, display->drawn_origin, display->drawn_size);
  _dev_drm_copy(drm, buf, origin, size);

  // That buffer has everything, and the one on screen lacks what was drawn
  drm->missed_size = (pix_size_t){0};
  _dev_drm_union(&drm->stale_origin, &drm->stale_size, display->drawn_origin,
                 display->drawn_size);
  _dev_drm_present(drm);
}

// Ready once the last flip has finished, and the last frame has been flipped to,
// which is tried again here if it couldn't be, without drawing it again
static bool _dev_drm_poll(pix_display_t *display) {
  _dev_drm_t *drm = _dev_drm_get(display);
  if (drm == NULL) {
    return false;
  }
  if (drm->flip_pending) {
    _dev_drm_read_events(drm, 0);
  }
  if (drm->present_pending && !drm->flip_pending) {
    _dev_drm_present(drm);
  }
  return !drm->flip_pending && !drm->present_pending;
}

static void _dev_drm_deinit(pix_display_t *display) {
  _dev_drm_ctx_t *ctx = _pix_display_context(display);
  _dev_drm_free(ctx->drm);
  ctx->drm = NULL;
}

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

// See dev/drm.h for the public doc.
pix_display_t *dev_drm_init(const char *device, uint16_t rotation) {
  if (device == NULL) {
    device = DEV_DRM_DEFAULT_DEVICE;
  }
  if (rotation != 0 && rotation != 90 && rotation != 180 && rotation != 270) {
    return NULL;
  }
  _dev_drm_t *drm = sys_calloc(1, sizeof(_dev_drm_t));
  if (drm == NULL) {
    return NULL;
  }
  drm->rotation = rotation;
  drm->fd = open(device, O_RDWR | O_CLOEXEC);
  if (drm->fd < 0) {
    sys_debugf("drm", "dev_drm_init: can't open %s: %s", device, strerror(errno));
    _dev_drm_free(drm);
    return NULL;
  }

  // Control of the display, which fails if something else has it, though
  // being the first to open the device can be enough
  _dev_drm_ioctl(drm->fd, DRM_IOCTL_SET_MASTER, NULL);
  if (!_dev_drm_find(drm)) {
    sys_debugf("drm", "dev_drm_init: no connected display on %s", device);
    _dev_drm_free(drm);
    return NULL;
  }

  // What's on screen now, and every connector it's on, to show again at the end
  drm->saved.crtc_id = drm->crtc_id;
  drm->have_saved = _dev_drm_ioctl(drm->fd, DRM_IOCTL_MODE_GETCRTC, &drm->saved) == 0 &&
                    drm->saved.mode_valid != 0 && _dev_drm_save_connectors(drm);

  // The buffers, and the bitmap which is drawn into, which are all black, and
  // which is the screen's size turned
  pix_size_t size = {.w = drm->mode.hdisplay, .h = drm->mode.vdisplay};
  if (rotation == 90 || rotation == 270) {
    size = (pix_size_t){.w = size.h, .h = size.w};
  }
  drm->shadow_stride = (size_t)size.w * 4;
  drm->shadow = sys_calloc((size_t)size.h, drm->shadow_stride);
  if (drm->shadow == NULL || !_dev_drm_buf_init(drm, &drm->buf[0]) ||
      !_dev_drm_buf_init(drm, &drm->buf[1])) {
    _dev_drm_free(drm);
    return NULL;
  }

  // The first buffer on screen
  if (!_dev_drm_set_crtc(drm, drm->buf[0].fb_id)) {
    sys_debugf("drm", "dev_drm_init: SETCRTC failed: %s", strerror(errno));
    drm->have_saved = false; // nothing changed on screen
    _dev_drm_free(drm);
    return NULL;
  }
  drm->front = 0;

  pix_display_t *display = _pix_display_alloc(&_dev_drm_ops, size, PIX_FMT_XRGB8888);
  if (display == NULL) {
    sys_debugf("drm", "dev_drm_init: display pool exhausted");
    _dev_drm_free(drm);
    return NULL;
  }
  _PIX_DISPLAY_LOCK();
  ((_dev_drm_ctx_t *)_pix_display_context(display))->drm = drm;
  _PIX_DISPLAY_UNLOCK();
  return display;
}

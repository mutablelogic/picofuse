#include "../../pix/private.h"
#include "private.h"
#include <picofuse/dev/ili9341.h>
#include <picofuse/sys.h>
#include <string.h>

// An ILI9341 as a pix display: drawn into an RGB565 bitmap in ordinary memory,
// which keeps what's drawn, and the area which changed sent to the panel in the
// background. Its rows are copied a few at a time into one of two wire buffers,
// big-endian as the panel wants them, and while one is sent the other is
// filled, from the callback of the one before. It's ready again once the last
// is sent.

///////////////////////////////////////////////////////////////////////////////
// CONSTANTS

// A wire buffer's size, which Linux's spidev takes in one transfer by default
#ifndef DEV_ILI9341_WIRE_BYTES
#define DEV_ILI9341_WIRE_BYTES 4096u
#endif

// How long deinitializing waits for the area being sent
#define DEV_ILI9341_SEND_TIMEOUT_MS 1000

///////////////////////////////////////////////////////////////////////////////
// TYPES

typedef struct {
  dev_ili9341_t *ili9341;
  uint8_t *shadow; // what's drawn into, in the CPU's byte order
  size_t stride;
  uint8_t *wire[2];
  size_t filled[2]; // the bytes in each wire buffer waiting to be sent, or 0

  // The area being sent, and the next of its rows to copy
  pix_point_t origin;
  pix_size_t size;
  uint16_t row;
  int sending_buf; // the wire buffer being sent

  volatile bool sending;
  volatile bool failed; // a transfer failed, so the area's sent again
} _dev_ili9341_display_t;

typedef struct {
  _dev_ili9341_display_t *d;
} _dev_ili9341_ctx_t;

_Static_assert(sizeof(_dev_ili9341_ctx_t) <= PIX_DISPLAY_CONTEXT_SIZE,
               "_dev_ili9341_ctx_t exceeds PIX_DISPLAY_CONTEXT_SIZE");

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

static _dev_ili9341_display_t *_dev_ili9341_get(pix_display_t *display) {
  _PIX_DISPLAY_LOCK();
  _dev_ili9341_display_t *d = ((_dev_ili9341_ctx_t *)_pix_display_context(display))->d;
  _PIX_DISPLAY_UNLOCK();
  return d;
}

// Copies as many of the area's rows as fit into a wire buffer, each pixel
// big-endian, and returns the bytes copied, or 0 once they're all copied
static size_t _dev_ili9341_fill(_dev_ili9341_display_t *d, int buf) {
  size_t row_bytes = (size_t)d->size.w * 2;
  size_t rows = DEV_ILI9341_WIRE_BYTES / row_bytes;
  uint8_t *out = d->wire[buf];
  size_t n = 0;
  for (size_t r = 0; r < rows && d->row < d->size.h; r++, d->row++) {
    const uint8_t *in = d->shadow + (size_t)(d->origin.y + d->row) * d->stride +
                        (size_t)d->origin.x * 2;
    for (uint16_t x = 0; x < d->size.w; x++) {
      uint16_t pixel;
      memcpy(&pixel, in + (size_t)x * 2, sizeof(pixel));
      out[n++] = (uint8_t)(pixel >> 8);
      out[n++] = (uint8_t)pixel;
    }
  }
  d->filled[buf] = n;
  return n;
}

// Once a wire buffer is sent, the other, which is filled, is sent, and this one
// filled with the next rows, until they're all sent. From the DMA's interrupt
// on a Pico, or a thread on a host.
static void _dev_ili9341_sent(hw_deviceio_t *device, size_t transferred, void *userdata) {
  _dev_ili9341_display_t *d = userdata;
  int done = d->sending_buf;
  if (transferred != d->filled[done]) {
    d->failed = true;
    d->sending = false;
    return;
  }
  d->filled[done] = 0;
  int next = done ^ 1;
  if (d->filled[next] == 0) {
    d->sending = false;
    return;
  }
  d->sending_buf = next;
  if (!hw_deviceio_xfr_async(device, d->wire[next], d->filled[next], 0, _dev_ili9341_sent, d)) {
    d->failed = true;
    d->sending = false;
    return;
  }
  _dev_ili9341_fill(d, done);
}

///////////////////////////////////////////////////////////////////////////////
// OPS

static pix_bitmap_t *_dev_ili9341_lock(pix_display_t *display) {
  _dev_ili9341_display_t *d = _dev_ili9341_get(display);
  if (d == NULL) {
    return NULL;
  }
  display->bitmap.data = d->shadow;
  display->bitmap.stride = d->stride;
  return &display->bitmap;
}

// Sends the area which was drawn: its window, and then its rows, in the
// background if the device can, and otherwise blocking
static void _dev_ili9341_unlock(pix_display_t *display) {
  _dev_ili9341_display_t *d = _dev_ili9341_get(display);
  if (d == NULL || display->drawn_size.w == 0 || display->drawn_size.h == 0) {
    return;
  }
  d->origin = display->drawn_origin;
  d->size = display->drawn_size;
  d->row = 0;
  d->failed = false;
  if (!_ili9341_set_window(d->ili9341, (uint16_t)d->origin.x, (uint16_t)d->origin.y,
                           d->size.w, d->size.h)) {
    d->failed = true;
    return;
  }

  // The first two buffers, and the first sent while the second waits
  hw_deviceio_t *device = d->ili9341->device;
  _dev_ili9341_fill(d, 0);
  _dev_ili9341_fill(d, 1);
  d->sending_buf = 0;
  d->sending = true;
  if (hw_deviceio_xfr_async(device, d->wire[0], d->filled[0], 0, _dev_ili9341_sent, d)) {
    return;
  }

  // Blocking, a buffer at a time, where the device can't send in the background
  d->sending = false;
  for (int buf = 0; d->filled[buf] > 0; buf ^= 1) {
    if (hw_deviceio_xfr(device, d->wire[buf], d->filled[buf], 0, 0) != d->filled[buf]) {
      d->failed = true;
      d->filled[0] = d->filled[1] = 0;
      return;
    }
    _dev_ili9341_fill(d, buf);
  }
}

// Ready once the area's sent, when one which failed is drawn again
static bool _dev_ili9341_poll(pix_display_t *display) {
  _dev_ili9341_display_t *d = _dev_ili9341_get(display);
  if (d == NULL || d->sending) {
    return false;
  }
  if (d->failed) {
    d->failed = false;
    pix_display_invalidate(display, d->origin, d->size);
  }
  return true;
}

static void _dev_ili9341_free(_dev_ili9341_display_t *d) {
  if (d == NULL) {
    return;
  }
  uint64_t start = sys_timestamp_ms();
  while (d->sending && sys_timestamp_ms() - start < DEV_ILI9341_SEND_TIMEOUT_MS) {
    sys_sleep_ms(1);
  }
  sys_free(d->wire[0]);
  sys_free(d->wire[1]);
  sys_free(d->shadow);
  sys_free(d);
}

static void _dev_ili9341_deinit(pix_display_t *display) {
  _dev_ili9341_ctx_t *ctx = _pix_display_context(display);
  _PIX_DISPLAY_LOCK();
  _dev_ili9341_display_t *d = ctx->d;
  ctx->d = NULL;
  _PIX_DISPLAY_UNLOCK();
  _dev_ili9341_free(d);
}

static const pix_display_ops_t _dev_ili9341_ops = {
    .lock = _dev_ili9341_lock,
    .unlock = _dev_ili9341_unlock,
    .poll = _dev_ili9341_poll,
    .deinit = _dev_ili9341_deinit,
};

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

// See dev/ili9341.h for the public doc.
pix_display_t *dev_ili9341_display(dev_ili9341_t *ili9341) {
  if (ili9341 == NULL) {
    return NULL;
  }
  pix_size_t size;
  dev_ili9341_size(ili9341, &size);

  _dev_ili9341_display_t *d = sys_calloc(1, sizeof(_dev_ili9341_display_t));
  if (d == NULL) {
    return NULL;
  }
  d->ili9341 = ili9341;
  d->stride = (size_t)size.w * 2;
  d->shadow = sys_calloc(size.h, d->stride);
  d->wire[0] = sys_malloc(DEV_ILI9341_WIRE_BYTES);
  d->wire[1] = sys_malloc(DEV_ILI9341_WIRE_BYTES);
  if (d->shadow == NULL || d->wire[0] == NULL || d->wire[1] == NULL) {
    _dev_ili9341_free(d);
    return NULL;
  }

  pix_display_t *display = _pix_display_alloc(&_dev_ili9341_ops, size, PIX_FMT_RGB565);
  if (display == NULL) {
    _dev_ili9341_free(d);
    return NULL;
  }
  _PIX_DISPLAY_LOCK();
  ((_dev_ili9341_ctx_t *)_pix_display_context(display))->d = d;
  _PIX_DISPLAY_UNLOCK();
  return display;
}

#include "../../pix/private.h"
#include "dbi.h"
#include <picofuse/sys.h>

// A DBI controller, such as an ILI9341 or ST7789, as a pix display: drawn into
// an RGB565 bitmap in ordinary memory, which keeps what's drawn, and the area
// which changed sent to the panel in the background. Its rows are copied a few
// at a time into one of two wire buffers, big-endian as the panel wants them,
// and while one is sent the other waits, filled. On a Pico, each transfer's
// callback starts the other's and then fills the one it sent, so the copying
// and the sending overlap. On a host it fills it first, as the next callback
// can run on another thread as soon as it's started. It's ready again once
// the last is sent.
//
// With the panel's tearing signal, on a Pico, the chain starts by waiting for
// it, sending no-operations, and then memory write and the pixels: a
// transposed display's columns, which are the panel's rows.
//
// The callbacks run one after another, each started by the one before, and
// `sending` hands the state between them and the caller: it's set, with a
// release, only after everything else, and read with an acquire first.

///////////////////////////////////////////////////////////////////////////////
// CONSTANTS

// A wire buffer's size: on a Pico, large enough that a whole screen's sent in
// few transfers, and elsewhere what Linux's spidev takes in one by default
#ifndef DEV_DBI_WIRE_BYTES
#ifdef SYSTEM_NAME_PICO
#define DEV_DBI_WIRE_BYTES 8192u
#else
#define DEV_DBI_WIRE_BYTES 4096u
#endif
#endif

// Waiting for the tearing signal: no-operation commands are sent, a chunk at
// a time, until it rises, or for at most as many chunks as two refreshes at
// 39 Hz take at 62.5 MHz, so without a panel there's no end to wait for
#define DEV_DBI_NOP_BYTES 1024u
#define DEV_DBI_NOP_MAX 400u

///////////////////////////////////////////////////////////////////////////////
// TYPES

typedef struct {
  _dev_dbi_t *dbi;
  uint8_t *shadow; // what's drawn into, in the CPU's byte order
  size_t stride;
  uint8_t *wire[2];
  size_t filled[2]; // the bytes in each wire buffer waiting to be sent, or 0

  // The area being sent, and the next of its rows to copy - its columns, if
  // it's transposed
  pix_point_t origin;
  pix_size_t size;
  uint16_t row;
  uint16_t nops; // the chunks of no-operations sent, waiting for the tearing signal
  int sending_buf; // the wire buffer being sent

  sys_atomic_t sending; // 1 from the first transfer until the last's callback
  bool failed;          // a transfer failed, so the area's sent again
} _dev_dbi_display_t;

typedef struct {
  _dev_dbi_display_t *d;
} _dev_dbi_ctx_t;

_Static_assert(sizeof(_dev_dbi_ctx_t) <= PIX_DISPLAY_CONTEXT_SIZE,
               "_dev_dbi_ctx_t exceeds PIX_DISPLAY_CONTEXT_SIZE");

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

static _dev_dbi_display_t *_dev_dbi_d_get(pix_display_t *display) {
  _PIX_DISPLAY_LOCK();
  _dev_dbi_display_t *d = ((_dev_dbi_ctx_t *)_pix_display_context(display))->d;
  _PIX_DISPLAY_UNLOCK();
  return d;
}

// Copies as many of the area's rows as fit into a wire buffer, each pixel
// big-endian, and returns the bytes copied, or 0 once they're all copied. The
// shadow and wire buffers are from the heap, and the pixels in them at even
// offsets, so they're read and written 16 bits at a time.
static size_t _dev_dbi_d_fill(_dev_dbi_display_t *d, int buf) {
  bool transpose = d->dbi->transpose;
  uint16_t count = transpose ? d->size.w : d->size.h; // rows sent
  uint16_t length = transpose ? d->size.h : d->size.w;
  size_t step = transpose ? d->stride / 2 : 1; // from one pixel sent to the next
  size_t rows = DEV_DBI_WIRE_BYTES / ((size_t)length * 2);
  uint16_t *out = (uint16_t *)d->wire[buf];
  size_t n = 0;
  for (size_t r = 0; r < rows && d->row < count; r++, d->row++) {
    uint16_t x = (uint16_t)d->origin.x + (transpose ? d->row : 0);
    uint16_t y = (uint16_t)d->origin.y + (transpose ? 0 : d->row);
    const uint16_t *in = (const uint16_t *)(d->shadow + (size_t)y * d->stride) + x;
    for (uint16_t i = 0; i < length; i++, in += step) {
      out[n++] = __builtin_bswap16(*in);
    }
  }
  d->filled[buf] = n * 2;
  return n * 2;
}

// The area's finished, or failed: the chip select's released, and then it's
// not sending, after which the callback doesn't touch it. The device's let go
// of as the callback returns, without starting another.
static void _dev_dbi_d_finish(_dev_dbi_display_t *d, bool failed) {
  _dev_dbi_deselect(d->dbi);
  d->failed = failed;
  sys_atomic_set(&d->sending, 0);
}

// Once a wire buffer is sent, it's filled with the next rows, and then the
// other, which is filled already, is sent, until they're all sent. From the
// DMA's interrupt on a Pico, or a thread on a host. Once the next is started,
// it doesn't touch the display again.
static void _dev_dbi_d_sent(hw_deviceio_t *device, size_t transferred, void *userdata) {
  _dev_dbi_display_t *d = userdata;
  int done = d->sending_buf;
  if (transferred != d->filled[done]) {
    _dev_dbi_d_finish(d, true);
    return;
  }
  int next = done ^ 1;
  if (d->filled[next] == 0) {
    d->filled[done] = 0;
    _dev_dbi_d_finish(d, false);
    return;
  }
#ifdef SYSTEM_NAME_PICO
  // On a Pico the next callback is the same interrupt's, which can't run until
  // this one returns, so the one sent is filled while the other's sent
  d->sending_buf = next;
  if (!hw_deviceio_xfr_async(device, d->wire[next], d->filled[next], 0, _dev_dbi_d_sent, d)) {
    _dev_dbi_d_finish(d, true);
    return;
  }
  _dev_dbi_d_fill(d, done);
#else
  _dev_dbi_d_fill(d, done);
  d->sending_buf = next;
  if (!hw_deviceio_xfr_async(device, d->wire[next], d->filled[next], 0, _dev_dbi_d_sent, d)) {
    _dev_dbi_d_finish(d, true);
  }
#endif
}

#ifdef SYSTEM_NAME_PICO
// Once memory write's sent, the pixels, from the first wire buffer
static void _dev_dbi_d_written(hw_deviceio_t *device, size_t transferred, void *userdata) {
  _dev_dbi_display_t *d = userdata;
  if (transferred != 1) {
    _dev_dbi_d_finish(d, true);
    return;
  }
  hw_gpio_set(d->dbi->dc_pin, true);
  d->sending_buf = 0;
  if (!hw_deviceio_xfr_async(device, d->wire[0], d->filled[0], 0, _dev_dbi_d_sent, d)) {
    _dev_dbi_d_finish(d, true);
  }
}

// No-operations, until the tearing signal's risen, at the start of a refresh,
// and then memory write. The panel refreshes from its top as the pixels are
// written from it, more slowly than they're written, so it shows the old ones
// or the new, and doesn't tear.
static void _dev_dbi_d_waited(hw_deviceio_t *device, size_t transferred, void *userdata) {
  static uint8_t nops[DEV_DBI_NOP_BYTES]; // DEV_DBI_NOP, which is zero
  _dev_dbi_display_t *d = userdata;
  if (transferred != 0 && transferred != sizeof(nops)) {
    _dev_dbi_d_finish(d, true);
    return;
  }
  if (!hw_gpio_rising_edge(d->dbi->te_pin) && d->nops++ < DEV_DBI_NOP_MAX) {
    if (!hw_deviceio_xfr_async(device, nops, sizeof(nops), 0, _dev_dbi_d_waited, d)) {
      _dev_dbi_d_finish(d, true);
    }
    return;
  }
  static uint8_t ramwr = DEV_DBI_RAMWR;
  if (!hw_deviceio_xfr_async(device, &ramwr, 1, 0, _dev_dbi_d_written, d)) {
    _dev_dbi_d_finish(d, true);
  }
}
#endif

///////////////////////////////////////////////////////////////////////////////
// OPS

static pix_bitmap_t *_dev_dbi_d_lock(pix_display_t *display) {
  _dev_dbi_display_t *d = _dev_dbi_d_get(display);
  if (d == NULL) {
    return NULL;
  }
  display->bitmap.data = d->shadow;
  display->bitmap.stride = d->stride;
  return &display->bitmap;
}

// Sends the area which was drawn: its window, and then its rows, in the
// background if the device can, and otherwise blocking
static void _dev_dbi_d_unlock(pix_display_t *display) {
  _dev_dbi_display_t *d = _dev_dbi_d_get(display);
  if (d == NULL || display->drawn_size.w == 0 || display->drawn_size.h == 0) {
    return;
  }
  d->origin = display->drawn_origin;
  d->size = display->drawn_size;
  d->row = 0;
  d->nops = 0;
  d->failed = false;
  hw_deviceio_t *device = d->dbi->device;

#ifdef SYSTEM_NAME_PICO
  // With a tearing signal, memory write's sent in the background once it
  // rises, by a chain which starts by waiting for it
  if (d->dbi->te_pin != NULL) {
    if (!_dev_dbi_window(d->dbi, (uint16_t)d->origin.x, (uint16_t)d->origin.y, d->size.w,
                         d->size.h)) {
      d->failed = true;
      return;
    }
    hw_gpio_rising_edge(d->dbi->te_pin); // forget one from before
    _dev_dbi_d_fill(d, 0);
    _dev_dbi_d_fill(d, 1);
    sys_atomic_set(&d->sending, 1);
    _dev_dbi_d_waited(device, 0, d);
    hw_deviceio_unlock(device); // held by the chain, if it started
    return;
  }
#endif

  if (!_dev_dbi_set_window(d->dbi, (uint16_t)d->origin.x, (uint16_t)d->origin.y,
                           d->size.w, d->size.h)) {
    d->failed = true;
    return;
  }

  // The first two buffers, and the first sent while the second waits
  _dev_dbi_d_fill(d, 0);
  _dev_dbi_d_fill(d, 1);
  d->sending_buf = 0;
  sys_atomic_set(&d->sending, 1);
  if (hw_deviceio_xfr_async(device, d->wire[0], d->filled[0], 0, _dev_dbi_d_sent, d)) {
    hw_deviceio_unlock(device); // held by the chain, until it's sent
    return;
  }

  // Blocking, a buffer at a time, where the device can't send in the background
  sys_atomic_set(&d->sending, 0);
  for (int buf = 0; d->filled[buf] > 0; buf ^= 1) {
    if (hw_deviceio_xfr(device, d->wire[buf], d->filled[buf], 0, 0) != d->filled[buf]) {
      d->failed = true;
      d->filled[0] = d->filled[1] = 0;
      break;
    }
    _dev_dbi_d_fill(d, buf);
  }
  _dev_dbi_end(d->dbi);
}

// Ready once the area's sent, when one which failed is drawn again. Its
// failure's read after `sending`, which publishes it.
static bool _dev_dbi_d_poll(pix_display_t *display) {
  _dev_dbi_display_t *d = _dev_dbi_d_get(display);
  if (d == NULL || sys_atomic_get(&d->sending) != 0) {
    return false;
  }
  if (d->failed) {
    d->failed = false;
    pix_display_invalidate(display, d->origin, d->size);
  }
  return true;
}

// Waits for the area being sent first, however long it takes, as a transfer
// on SPI always finishes, and its callback doesn't touch the display once it's
// not sending
static void _dev_dbi_d_free(_dev_dbi_display_t *d) {
  if (d == NULL) {
    return;
  }
  while (sys_atomic_get(&d->sending) != 0) {
    sys_sleep_ms(1);
  }
  sys_free(d->wire[0]);
  sys_free(d->wire[1]);
  sys_free(d->shadow);
  sys_free(d);
}

static void _dev_dbi_d_deinit(pix_display_t *display) {
  _dev_dbi_ctx_t *ctx = _pix_display_context(display);
  _PIX_DISPLAY_LOCK();
  _dev_dbi_display_t *d = ctx->d;
  ctx->d = NULL;
  _PIX_DISPLAY_UNLOCK();
  _dev_dbi_d_free(d);
}

static const pix_display_ops_t _dev_dbi_d_ops = {
    .lock = _dev_dbi_d_lock,
    .unlock = _dev_dbi_d_unlock,
    .poll = _dev_dbi_d_poll,
    .deinit = _dev_dbi_d_deinit,
};

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

// For each driver's own dev_*_display() - see dev/ili9341.h and dev/st7789.h
pix_display_t *_dev_dbi_display(_dev_dbi_t *dbi) {
  if (dbi == NULL) {
    return NULL;
  }
  pix_size_t size = dbi->size;

  _dev_dbi_display_t *d = sys_calloc(1, sizeof(_dev_dbi_display_t));
  if (d == NULL) {
    return NULL;
  }
  d->dbi = dbi;
  d->stride = (size_t)size.w * 2;
  d->shadow = sys_calloc(size.h, d->stride);
  d->wire[0] = sys_malloc(DEV_DBI_WIRE_BYTES);
  d->wire[1] = sys_malloc(DEV_DBI_WIRE_BYTES);
  if (d->shadow == NULL || d->wire[0] == NULL || d->wire[1] == NULL) {
    _dev_dbi_d_free(d);
    return NULL;
  }

  pix_display_t *display = _pix_display_alloc(&_dev_dbi_d_ops, size, PIX_FMT_RGB565);
  if (display == NULL) {
    _dev_dbi_d_free(d);
    return NULL;
  }
  _PIX_DISPLAY_LOCK();
  ((_dev_dbi_ctx_t *)_pix_display_context(display))->d = d;
  _PIX_DISPLAY_UNLOCK();
  return display;
}

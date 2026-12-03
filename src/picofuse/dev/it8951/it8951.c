#include "../../pix/private.h"
#include <picofuse/dev/it8951.h>
#include <picofuse/sys.h>
#include <string.h>

// An IT8951 e-paper controller over SPI, in 16-bit words, big-endian, each
// transfer starting with a word which says what follows: a command, data
// written, or data read, after a dummy word. HRDY's high when it's ready for
// the next transfer. Images are loaded into its memory, four bits a pixel,
// big-endian, so the leftmost is in a byte's high nibble as PIX_FMT_GRAY4's,
// rotated as they're loaded, and then an area of the panel is refreshed from
// it.
//
// Each preamble and what follows it is one transfer, with the chip select
// asserted for it and not between: Linux's spidev pulses its own for each, so
// HRDY's waited for before each transfer, rather than between a preamble and
// its words too. A GPIO chip select, which the device asserts while it's
// locked, is the same, as each transfer is locked on its own; the driver's own
// lock keeps a command and its arguments together.

///////////////////////////////////////////////////////////////////////////////
// CONSTANTS

// What a transfer is
#define IT8951_PREAMBLE_COMMAND 0x6000u
#define IT8951_PREAMBLE_WRITE 0x0000u
#define IT8951_PREAMBLE_READ 0x1000u

// Commands
#define IT8951_SYS_RUN 0x0001u
#define IT8951_STANDBY 0x0002u
#define IT8951_REG_READ 0x0010u
#define IT8951_REG_WRITE 0x0011u
#define IT8951_LOAD_IMAGE_AREA 0x0021u
#define IT8951_LOAD_IMAGE_END 0x0022u
#define IT8951_DISPLAY_AREA 0x0034u
#define IT8951_VCOM 0x0039u
#define IT8951_DEVICE_INFO 0x0302u

// Registers
#define IT8951_REG_I80CPCR 0x0004u // packed writes
#define IT8951_REG_LISAR 0x0208u   // where an image is loaded, low and high
#define IT8951_REG_LUTAFSR 0x1224u // nonzero while a refresh is running

// Loading: big-endian, four bits a pixel, and a rotation
#define IT8951_LOAD_BIG_ENDIAN (1u << 8)
#define IT8951_LOAD_4BPP (2u << 4)
#define IT8951_LOAD_ROTATE_180 2u

// Refreshes: one which flashes, in sixteen grays, and one in black and white
#define IT8951_MODE_DU 1u
#define IT8951_MODE_GC16 2u

// Device info: width, height, where images go, and two versions
#define IT8951_INFO_WORDS 20u

// What's sent in a transfer: a preamble and its words, at most what Linux's
// spidev takes by default
#define IT8951_CHUNK 4096u

// How long it can be unready: after a reset, it starts up, and for a transfer
#define IT8951_RESET_TIMEOUT_MS 5000u
#define IT8951_READY_TIMEOUT_MS 1000u
#define IT8951_REFRESH_TIMEOUT_MS 10000u

///////////////////////////////////////////////////////////////////////////////
// TYPES

struct dev_it8951_t {
  hw_deviceio_t *device;
  sys_mutex_t *lock;  // a command and its arguments, and the buffer
  hw_gpio_t *hrdy_pin;
  pix_size_t panel;   // as the controller has it, without the rotation
  uint32_t image;     // where images are loaded
  bool rotated;       // by 180 degrees
  bool fast;
  uint8_t partial;
  uint8_t buf[IT8951_CHUNK];
};

typedef struct {
  dev_it8951_t *it8951;
  uint8_t *shadow; // PIX_FMT_GRAY4
  size_t stride;
  bool full;     // there's been a full refresh
  uint8_t since; // partial refreshes since the last full one
  bool failed;   // a refresh couldn't be sent, so it's drawn again
} _dev_it8951_display_t;

typedef struct {
  _dev_it8951_display_t *d;
} _dev_it8951_ctx_t;

_Static_assert(sizeof(_dev_it8951_ctx_t) <= PIX_DISPLAY_CONTEXT_SIZE,
               "_dev_it8951_ctx_t exceeds PIX_DISPLAY_CONTEXT_SIZE");

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

// Waits for the controller to be ready, for up to a timeout
static bool _it8951_ready(const dev_it8951_t *it8951, uint32_t timeout_ms) {
  uint64_t start = sys_timestamp_ms();
  while (!hw_gpio_get(it8951->hrdy_pin)) {
    if (sys_timestamp_ms() - start >= timeout_ms) {
      return false;
    }
    sys_sleep_ms(1);
  }
  return true;
}

static void _it8951_put(uint8_t *out, uint16_t word) {
  out[0] = (uint8_t)(word >> 8);
  out[1] = (uint8_t)word;
}

// A transfer, once the controller's ready, with the device locked for it
// alone, so its chip select's asserted for it and not between
static bool _it8951_xfr(dev_it8951_t *it8951, size_t tx, size_t rx) {
  if (!_it8951_ready(it8951, IT8951_READY_TIMEOUT_MS) || !hw_deviceio_lock(it8951->device)) {
    return false;
  }
  bool ok = hw_deviceio_xfr(it8951->device, it8951->buf, tx, rx, 0) == tx + rx;
  hw_deviceio_unlock(it8951->device);
  return ok;
}

static bool _it8951_send(dev_it8951_t *it8951, size_t n) { return _it8951_xfr(it8951, n, 0); }

// A preamble and words, which fit in the buffer
static bool _it8951_words(dev_it8951_t *it8951, uint16_t preamble, const uint16_t *words,
                          size_t n) {
  _it8951_put(it8951->buf, preamble);
  for (size_t i = 0; i < n; i++) {
    _it8951_put(it8951->buf + 2 + 2 * i, words[i]);
  }
  return _it8951_send(it8951, 2 + 2 * n);
}

// A command, and its arguments, each a write of its own
static bool _it8951_command(dev_it8951_t *it8951, uint16_t cmd, const uint16_t *args, size_t n) {
  if (!_it8951_words(it8951, IT8951_PREAMBLE_COMMAND, &cmd, 1)) {
    return false;
  }
  for (size_t i = 0; i < n; i++) {
    if (!_it8951_words(it8951, IT8951_PREAMBLE_WRITE, &args[i], 1)) {
      return false;
    }
  }
  return true;
}

// Reads words, after the read preamble and a dummy word
static bool _it8951_read(dev_it8951_t *it8951, uint16_t *words, size_t n) {
  _it8951_put(it8951->buf, IT8951_PREAMBLE_READ);
  _it8951_put(it8951->buf + 2, 0);
  if (!_it8951_xfr(it8951, 4, 2 * n)) {
    return false;
  }
  for (size_t i = 0; i < n; i++) {
    words[i] = (uint16_t)(it8951->buf[4 + 2 * i] << 8 | it8951->buf[5 + 2 * i]);
  }
  return true;
}

static bool _it8951_reg_write(dev_it8951_t *it8951, uint16_t reg, uint16_t value) {
  uint16_t args[] = {reg, value};
  return _it8951_command(it8951, IT8951_REG_WRITE, args, 2);
}

// Whether a refresh is running, which is true if it can't be asked
static bool _it8951_busy(dev_it8951_t *it8951) {
  uint16_t reg = IT8951_REG_LUTAFSR, value = 1;
  if (!sys_mutex_lock(it8951->lock)) {
    return true;
  }
  bool ok = _it8951_command(it8951, IT8951_REG_READ, &reg, 1) && _it8951_read(it8951, &value, 1);
  sys_mutex_unlock(it8951->lock);
  return !ok || value != 0;
}

static bool _it8951_wait(dev_it8951_t *it8951, uint32_t timeout_ms) {
  uint64_t start = sys_timestamp_ms();
  while (_it8951_busy(it8951)) {
    if (sys_timestamp_ms() - start >= timeout_ms) {
      return false;
    }
    sys_sleep_ms(5);
  }
  return true;
}

// Loads an area of the bitmap, at its rotation, which the controller turns
// over, and refreshes it on the panel, where it's landed. Its columns are in
// fours, each a 16-bit word.
static bool _it8951_refresh(dev_it8951_t *it8951, const _dev_it8951_display_t *d, uint16_t x,
                            uint16_t y, uint16_t w, uint16_t h, uint16_t mode) {
  uint16_t lisar[] = {IT8951_REG_LISAR + 2, (uint16_t)(it8951->image >> 16)};
  uint16_t area[] = {(uint16_t)(IT8951_LOAD_BIG_ENDIAN | IT8951_LOAD_4BPP | (it8951->rotated ? IT8951_LOAD_ROTATE_180 : 0)),
                     x, y, w, h};
  if (!_it8951_command(it8951, IT8951_REG_WRITE, lisar, 2) ||
      !_it8951_reg_write(it8951, IT8951_REG_LISAR, (uint16_t)it8951->image) ||
      !_it8951_command(it8951, IT8951_LOAD_IMAGE_AREA, area, 5)) {
    return false;
  }

  // Its rows, as many as fit in each transfer, after a write preamble
  size_t row = w / 2u, n = 2;
  _it8951_put(it8951->buf, IT8951_PREAMBLE_WRITE);
  for (uint16_t i = 0; i < h; i++) {
    const uint8_t *in = d->shadow + (size_t)(y + i) * d->stride + x / 2u;
    for (size_t done = 0; done < row;) {
      size_t take = row - done < IT8951_CHUNK - n ? row - done : IT8951_CHUNK - n;
      memcpy(it8951->buf + n, in + done, take);
      n += take, done += take;
      if (n == IT8951_CHUNK) {
        if (!_it8951_send(it8951, n)) {
          return false;
        }
        n = 2;
      }
    }
  }
  if ((n > 2 && !_it8951_send(it8951, n)) ||
      !_it8951_command(it8951, IT8951_LOAD_IMAGE_END, NULL, 0)) {
    return false;
  }

  // Where it's landed on the panel, turned over too
  if (it8951->rotated) {
    x = (uint16_t)(it8951->panel.w - x - w);
    y = (uint16_t)(it8951->panel.h - y - h);
  }
  uint16_t display[] = {x, y, w, h, mode};
  return _it8951_command(it8951, IT8951_DISPLAY_AREA, display, 5);
}

///////////////////////////////////////////////////////////////////////////////
// DISPLAY

static _dev_it8951_display_t *_it8951_get(pix_display_t *display) {
  _PIX_DISPLAY_LOCK();
  _dev_it8951_display_t *d = ((_dev_it8951_ctx_t *)_pix_display_context(display))->d;
  _PIX_DISPLAY_UNLOCK();
  return d;
}

static pix_bitmap_t *_it8951_lock(pix_display_t *display) {
  _dev_it8951_display_t *d = _it8951_get(display);
  if (d == NULL) {
    return NULL;
  }
  display->bitmap.data = d->shadow;
  display->bitmap.stride = d->stride;
  return &display->bitmap;
}

// A full refresh, in sixteen grays, or a partial one of what was redrawn, its
// columns rounded out to fours, in sixteen grays or black and white
static void _it8951_unlock(pix_display_t *display) {
  _dev_it8951_display_t *d = _it8951_get(display);
  if (d == NULL) {
    return;
  }
  dev_it8951_t *it8951 = d->it8951;
  bool partial = d->full && d->since < it8951->partial && display->drawn_size.w > 0 &&
                 display->drawn_size.h > 0;
  uint16_t x = 0, y = 0, w = it8951->panel.w, h = it8951->panel.h;
  uint16_t mode = IT8951_MODE_GC16;
  if (partial) {
    x = (uint16_t)(display->drawn_origin.x & ~3);
    w = (uint16_t)(((display->drawn_origin.x + display->drawn_size.w + 3) & ~3) - x);
    y = (uint16_t)display->drawn_origin.y;
    h = display->drawn_size.h;
    mode = it8951->fast ? IT8951_MODE_DU : IT8951_MODE_GC16;
  }
  bool ok = sys_mutex_lock(it8951->lock);
  if (ok) {
    ok = _it8951_refresh(it8951, d, x, y, w, h, mode);
    sys_mutex_unlock(it8951->lock);
  }
  d->failed = !ok;
  if (partial) {
    d->since++;
  } else {
    d->full = ok;
    d->since = 0;
  }
}

// Ready once the panel isn't busy, when one which failed is drawn again
static bool _it8951_poll(pix_display_t *display) {
  _dev_it8951_display_t *d = _it8951_get(display);
  if (d == NULL || _it8951_busy(d->it8951)) {
    return false;
  }
  if (d->failed) {
    d->failed = false;
    pix_display_invalidate_all(display);
  }
  return true;
}

static void _it8951_free(_dev_it8951_display_t *d) {
  if (d == NULL) {
    return;
  }
  _it8951_wait(d->it8951, IT8951_REFRESH_TIMEOUT_MS);
  sys_free(d->shadow);
  sys_free(d);
}

static void _it8951_deinit(pix_display_t *display) {
  _dev_it8951_ctx_t *ctx = _pix_display_context(display);
  _PIX_DISPLAY_LOCK();
  _dev_it8951_display_t *d = ctx->d;
  ctx->d = NULL;
  _PIX_DISPLAY_UNLOCK();
  _it8951_free(d);
}

static const pix_display_ops_t _it8951_ops = {
    .lock = _it8951_lock,
    .unlock = _it8951_unlock,
    .poll = _it8951_poll,
    .deinit = _it8951_deinit,
};

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

// Running, the panel's size and where images go, packed writes, and its VCOM
static bool _it8951_setup(dev_it8951_t *it8951, uint16_t vcom) {
  uint16_t info[IT8951_INFO_WORDS];
  if (!_it8951_command(it8951, IT8951_SYS_RUN, NULL, 0) ||
      !_it8951_command(it8951, IT8951_DEVICE_INFO, NULL, 0) ||
      !_it8951_read(it8951, info, IT8951_INFO_WORDS) ||
      !_it8951_reg_write(it8951, IT8951_REG_I80CPCR, 0x0001)) {
    return false;
  }
  it8951->panel = (pix_size_t){.w = info[0], .h = info[1]};
  it8951->image = (uint32_t)info[3] << 16 | info[2];
  if (it8951->panel.w == 0 || it8951->panel.h == 0 || it8951->panel.w % 4 != 0 ||
      it8951->panel.w == 0xFFFF || it8951->panel.h == 0xFFFF) {
    return false; // nothing answered
  }
  uint16_t set[] = {0x0001, vcom};
  return vcom == 0 || _it8951_command(it8951, IT8951_VCOM, set, 2);
}

dev_it8951_t *dev_it8951_init(hw_deviceio_t *device, hw_gpio_t *rst_pin, hw_gpio_t *hrdy_pin,
                              const dev_it8951_config_t *config) {
  dev_it8951_config_t c = config == NULL ? (dev_it8951_config_t){0} : *config;
  if (device == NULL || hrdy_pin == NULL || (c.rotation != 0 && c.rotation != 180)) {
    return NULL;
  }
  dev_it8951_t *it8951 = sys_calloc(1, sizeof(*it8951));
  if (it8951 == NULL) {
    return NULL;
  }
  it8951->device = device;
  it8951->lock = sys_mutex_init();
  if (it8951->lock == NULL) {
    sys_free(it8951);
    return NULL;
  }
  it8951->hrdy_pin = hrdy_pin;
  it8951->rotated = c.rotation == 180;
  it8951->fast = c.fast;
  it8951->partial = c.partial;

  hw_gpio_set_mode(hrdy_pin, hw_gpio_input);
  if (rst_pin != NULL) {
    hw_gpio_set_mode(rst_pin, hw_gpio_output);
    hw_gpio_set(rst_pin, false);
    sys_sleep_ms(100);
    hw_gpio_set(rst_pin, true);
  }
  bool ok = _it8951_ready(it8951, IT8951_RESET_TIMEOUT_MS) && sys_mutex_lock(it8951->lock);
  if (ok) {
    ok = _it8951_setup(it8951, c.vcom);
    sys_mutex_unlock(it8951->lock);
  }
  if (!ok) {
    sys_mutex_deinit(it8951->lock);
    sys_free(it8951);
    return NULL;
  }
  return it8951;
}

void dev_it8951_deinit(dev_it8951_t *it8951) {
  if (it8951 == NULL) {
    return;
  }
  if (_it8951_wait(it8951, IT8951_REFRESH_TIMEOUT_MS) && sys_mutex_lock(it8951->lock)) {
    _it8951_command(it8951, IT8951_STANDBY, NULL, 0);
    sys_mutex_unlock(it8951->lock);
  }
  sys_mutex_deinit(it8951->lock);
  sys_free(it8951);
}

void dev_it8951_size(const dev_it8951_t *it8951, pix_size_t *out_size) {
  if (it8951 != NULL && out_size != NULL) {
    *out_size = it8951->panel; // the same turned over
  }
}

uint16_t dev_it8951_vcom(dev_it8951_t *it8951) {
  uint16_t get = 0x0000, vcom = 0;
  if (it8951 == NULL || !sys_mutex_lock(it8951->lock)) {
    return 0;
  }
  bool ok = _it8951_command(it8951, IT8951_VCOM, &get, 1) && _it8951_read(it8951, &vcom, 1);
  sys_mutex_unlock(it8951->lock);
  return ok ? vcom : 0;
}

bool dev_it8951_busy(dev_it8951_t *it8951) { return it8951 != NULL && _it8951_busy(it8951); }

pix_display_t *dev_it8951_display(dev_it8951_t *it8951) {
  if (it8951 == NULL) {
    return NULL;
  }
  _dev_it8951_display_t *d = sys_calloc(1, sizeof(_dev_it8951_display_t));
  if (d == NULL) {
    return NULL;
  }
  d->it8951 = it8951;
  d->stride = it8951->panel.w / 2u;
  d->shadow = sys_malloc(d->stride * it8951->panel.h);
  if (d->shadow == NULL) {
    sys_free(d);
    return NULL;
  }
  memset(d->shadow, 0xFF, d->stride * it8951->panel.h); // white
  pix_display_t *display = _pix_display_alloc(&_it8951_ops, it8951->panel, PIX_FMT_GRAY4);
  if (display == NULL) {
    sys_free(d->shadow);
    sys_free(d);
    return NULL;
  }
  _PIX_DISPLAY_LOCK();
  ((_dev_it8951_ctx_t *)_pix_display_context(display))->d = d;
  _PIX_DISPLAY_UNLOCK();
  return display;
}

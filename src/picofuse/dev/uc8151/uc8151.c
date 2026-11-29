#include "../../pix/private.h"
#include "../dbi/dbi.h"
#include <picofuse/dev/uc8151.h>
#include <picofuse/sys.h>
#include <string.h>

// A UC8151 e-ink panel, with its start-up and refresh as Pimoroni's driver does
// them (pimoroni-pico, drivers/uc8151, MIT licence), over the same command
// protocol as the DBI controllers: a command with /DC low and its data with /DC
// high, within one chip select. BUSY is low while the panel's busy.

///////////////////////////////////////////////////////////////////////////////
// CONSTANTS

// Commands
#define UC8151_PSR 0x00u  // panel setting
#define UC8151_PWR 0x01u  // power setting
#define UC8151_POF 0x02u  // power off
#define UC8151_PFS 0x03u  // power off sequence
#define UC8151_PON 0x04u  // power on
#define UC8151_BTST 0x06u // booster soft start
#define UC8151_DTM2 0x13u // data, the new frame
#define UC8151_DSP 0x11u  // data stop
#define UC8151_DRF 0x12u  // display refresh
#define UC8151_PLL 0x30u  // frame rate
#define UC8151_TSE 0x41u  // temperature sensor
#define UC8151_CDI 0x50u  // VCOM and data interval
#define UC8151_TCON 0x60u // gate and source non-overlap
#define UC8151_PTOU 0x92u // partial mode off

// Panel setting (00h): 128x296, black and white, the booster on, no soft reset,
// the controller's own waveforms, and the scan for a rotation
#define UC8151_PSR_RES_128X296 0x80u
#define UC8151_PSR_FORMAT_BW 0x10u
#define UC8151_PSR_SCAN_UP 0x08u
#define UC8151_PSR_SHIFT_RIGHT 0x04u
#define UC8151_PSR_BOOSTER_ON 0x02u
#define UC8151_PSR_RESET_NONE 0x01u

// The frame: a column of 128 pixels at a time, 16 bytes, the top pixel in the
// first byte's most significant bit, and 1 white
#define UC8151_COLUMN_BYTES (DEV_UC8151_HEIGHT / 8u)
#define UC8151_FRAME_BYTES (DEV_UC8151_WIDTH * UC8151_COLUMN_BYTES)

// How long the panel can be busy: a reset or power on, and a refresh
#define UC8151_READY_TIMEOUT_MS 1000u
#define UC8151_REFRESH_TIMEOUT_MS 10000u

///////////////////////////////////////////////////////////////////////////////
// TYPES

struct dev_uc8151_t {
  _dev_dbi_t dbi; // the command protocol, with the driver's chip select
  hw_gpio_t *busy_pin;
};

typedef struct {
  dev_uc8151_t *uc8151;
  uint8_t *shadow; // PIX_FMT_MONO, row by row
  size_t stride;
  uint8_t *frame;  // the panel's order, column by column
  bool failed;     // a refresh couldn't be sent, so it's drawn again
} _dev_uc8151_display_t;

typedef struct {
  _dev_uc8151_display_t *d;
} _dev_uc8151_ctx_t;

_Static_assert(sizeof(_dev_uc8151_ctx_t) <= PIX_DISPLAY_CONTEXT_SIZE,
               "_dev_uc8151_ctx_t exceeds PIX_DISPLAY_CONTEXT_SIZE");

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

static bool _uc8151_busy(const dev_uc8151_t *uc8151) { return !hw_gpio_get(uc8151->busy_pin); }

// Waits for the panel not to be busy, for up to a timeout, and returns whether
// it isn't
static bool _uc8151_wait(const dev_uc8151_t *uc8151, uint32_t timeout_ms) {
  uint64_t start = sys_timestamp_ms();
  while (_uc8151_busy(uc8151)) {
    if (sys_timestamp_ms() - start >= timeout_ms) {
      return false;
    }
    sys_sleep_ms(1);
  }
  return true;
}

static bool _uc8151_command(dev_uc8151_t *uc8151, uint8_t cmd, const uint8_t *data, size_t n) {
  return _dev_dbi_command(&uc8151->dbi, cmd, data, n);
}

// Its settings, powered on and off again, as Pimoroni's setup() does
static bool _uc8151_setup(dev_uc8151_t *uc8151, uint16_t rotation) {
  uint8_t psr = UC8151_PSR_RES_128X296 | UC8151_PSR_FORMAT_BW | UC8151_PSR_BOOSTER_ON |
                UC8151_PSR_RESET_NONE |
                (rotation == 180 ? UC8151_PSR_SCAN_UP : UC8151_PSR_SHIFT_RIGHT);
  static const uint8_t pwr[] = {0x03, 0x00, 0x2b, 0x2b, 0x2b}; // internal, 16V
  static const uint8_t btst[] = {0x17, 0x17, 0x17}; // 10ms, strength 3, 6.58us
  static const uint8_t pfs = 0x00;                  // one frame
  static const uint8_t tse = 0x00;                  // internal, no offset
  static const uint8_t tcon = 0x22;
  static const uint8_t cdi = 0x9C; // 0 black and 1 white
  static const uint8_t pll = 0x3A; // 100Hz
  return _uc8151_command(uc8151, UC8151_PSR, &psr, 1) &&
         _uc8151_command(uc8151, UC8151_PWR, pwr, sizeof(pwr)) &&
         _uc8151_command(uc8151, UC8151_PON, NULL, 0) &&
         _uc8151_wait(uc8151, UC8151_READY_TIMEOUT_MS) &&
         _uc8151_command(uc8151, UC8151_BTST, btst, sizeof(btst)) &&
         _uc8151_command(uc8151, UC8151_PFS, &pfs, 1) &&
         _uc8151_command(uc8151, UC8151_TSE, &tse, 1) &&
         _uc8151_command(uc8151, UC8151_TCON, &tcon, 1) &&
         _uc8151_command(uc8151, UC8151_CDI, &cdi, 1) &&
         _uc8151_command(uc8151, UC8151_PLL, &pll, 1) &&
         _uc8151_command(uc8151, UC8151_POF, NULL, 0) &&
         _uc8151_wait(uc8151, UC8151_READY_TIMEOUT_MS);
}

///////////////////////////////////////////////////////////////////////////////
// DISPLAY

static _dev_uc8151_display_t *_uc8151_get(pix_display_t *display) {
  _PIX_DISPLAY_LOCK();
  _dev_uc8151_display_t *d = ((_dev_uc8151_ctx_t *)_pix_display_context(display))->d;
  _PIX_DISPLAY_UNLOCK();
  return d;
}

static pix_bitmap_t *_uc8151_lock(pix_display_t *display) {
  _dev_uc8151_display_t *d = _uc8151_get(display);
  if (d == NULL) {
    return NULL;
  }
  display->bitmap.data = d->shadow;
  display->bitmap.stride = d->stride;
  return &display->bitmap;
}

// The bitmap, in the panel's column order, and a refresh, which the panel's
// busy for until it's done
static void _uc8151_unlock(pix_display_t *display) {
  _dev_uc8151_display_t *d = _uc8151_get(display);
  if (d == NULL) {
    return;
  }
  for (uint16_t x = 0; x < DEV_UC8151_WIDTH; x++) {
    uint8_t in_mask = (uint8_t)(0x80u >> (x & 7));
    const uint8_t *in = d->shadow + x / 8;
    uint8_t *out = d->frame + (size_t)x * UC8151_COLUMN_BYTES;
    for (uint16_t bank = 0; bank < UC8151_COLUMN_BYTES; bank++) {
      uint8_t byte = 0;
      for (uint16_t bit = 0; bit < 8; bit++) {
        if (in[(size_t)(bank * 8 + bit) * d->stride] & in_mask) {
          byte |= (uint8_t)(0x80u >> bit);
        }
      }
      out[bank] = byte;
    }
  }
  dev_uc8151_t *uc8151 = d->uc8151;
  d->failed = !(_uc8151_command(uc8151, UC8151_PON, NULL, 0) &&
                _uc8151_command(uc8151, UC8151_PTOU, NULL, 0) &&
                _uc8151_command(uc8151, UC8151_DTM2, d->frame, UC8151_FRAME_BYTES) &&
                _uc8151_command(uc8151, UC8151_DSP, NULL, 0) &&
                _uc8151_command(uc8151, UC8151_DRF, NULL, 0));
}

// Ready once the panel isn't busy, when one which failed is drawn again
static bool _uc8151_poll(pix_display_t *display) {
  _dev_uc8151_display_t *d = _uc8151_get(display);
  if (d == NULL || _uc8151_busy(d->uc8151)) {
    return false;
  }
  if (d->failed) {
    d->failed = false;
    pix_display_invalidate_all(display);
  }
  return true;
}

static void _uc8151_free(_dev_uc8151_display_t *d) {
  if (d == NULL) {
    return;
  }
  _uc8151_wait(d->uc8151, UC8151_REFRESH_TIMEOUT_MS);
  sys_free(d->frame);
  sys_free(d->shadow);
  sys_free(d);
}

static void _uc8151_deinit(pix_display_t *display) {
  _dev_uc8151_ctx_t *ctx = _pix_display_context(display);
  _PIX_DISPLAY_LOCK();
  _dev_uc8151_display_t *d = ctx->d;
  ctx->d = NULL;
  _PIX_DISPLAY_UNLOCK();
  _uc8151_free(d);
}

static const pix_display_ops_t _uc8151_ops = {
    .lock = _uc8151_lock,
    .unlock = _uc8151_unlock,
    .poll = _uc8151_poll,
    .deinit = _uc8151_deinit,
};

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

dev_uc8151_t *dev_uc8151_init(hw_deviceio_t *device, hw_gpio_t *cs_pin, hw_gpio_t *dc_pin,
                              hw_gpio_t *rst_pin, hw_gpio_t *busy_pin,
                              const dev_uc8151_config_t *config) {
  uint16_t rotation = config == NULL ? 0 : config->rotation;
  if (device == NULL || cs_pin == NULL || dc_pin == NULL || busy_pin == NULL ||
      (rotation != 0 && rotation != 180)) {
    return NULL;
  }
  dev_uc8151_t *uc8151 = sys_calloc(1, sizeof(*uc8151));
  if (uc8151 == NULL) {
    return NULL;
  }
  uc8151->dbi = (_dev_dbi_t){.device = device,
                             .cs_pin = cs_pin,
                             .dc_pin = dc_pin,
                             .rst_pin = rst_pin,
                             .size = {.w = DEV_UC8151_WIDTH, .h = DEV_UC8151_HEIGHT}};
  uc8151->busy_pin = busy_pin;

  hw_gpio_set_mode(dc_pin, hw_gpio_output);
  hw_gpio_set_mode(cs_pin, hw_gpio_output);
  hw_gpio_set(cs_pin, true);
  hw_gpio_set_mode(busy_pin, hw_gpio_pullup);
  if (rst_pin != NULL) {
    hw_gpio_set_mode(rst_pin, hw_gpio_output);
    hw_gpio_set(rst_pin, false);
    sys_sleep_ms(10);
    hw_gpio_set(rst_pin, true);
    sys_sleep_ms(10);
  }
  if (!_uc8151_wait(uc8151, UC8151_READY_TIMEOUT_MS) || !_uc8151_setup(uc8151, rotation)) {
    sys_free(uc8151);
    return NULL;
  }
  return uc8151;
}

void dev_uc8151_deinit(dev_uc8151_t *uc8151) {
  if (uc8151 == NULL) {
    return;
  }
  _uc8151_wait(uc8151, UC8151_REFRESH_TIMEOUT_MS);
  sys_free(uc8151);
}

void dev_uc8151_size(const dev_uc8151_t *uc8151, pix_size_t *out_size) {
  if (uc8151 != NULL && out_size != NULL) {
    *out_size = uc8151->dbi.size;
  }
}

bool dev_uc8151_busy(const dev_uc8151_t *uc8151) {
  return uc8151 != NULL && _uc8151_busy(uc8151);
}

pix_display_t *dev_uc8151_display(dev_uc8151_t *uc8151) {
  if (uc8151 == NULL) {
    return NULL;
  }
  _dev_uc8151_display_t *d = sys_calloc(1, sizeof(_dev_uc8151_display_t));
  if (d == NULL) {
    return NULL;
  }
  d->uc8151 = uc8151;
  d->stride = DEV_UC8151_WIDTH / 8;
  d->shadow = sys_calloc(DEV_UC8151_HEIGHT, d->stride);
  d->frame = sys_malloc(UC8151_FRAME_BYTES);
  if (d->shadow == NULL || d->frame == NULL) {
    sys_free(d->frame);
    sys_free(d->shadow);
    sys_free(d);
    return NULL;
  }
  pix_display_t *display = _pix_display_alloc(
      &_uc8151_ops, (pix_size_t){.w = DEV_UC8151_WIDTH, .h = DEV_UC8151_HEIGHT}, PIX_FMT_MONO);
  if (display == NULL) {
    sys_free(d->frame);
    sys_free(d->shadow);
    sys_free(d);
    return NULL;
  }
  _PIX_DISPLAY_LOCK();
  ((_dev_uc8151_ctx_t *)_pix_display_context(display))->d = d;
  _PIX_DISPLAY_UNLOCK();
  return display;
}

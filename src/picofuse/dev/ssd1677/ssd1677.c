#include "../../pix/private.h"
#include "../dbi/dbi.h"
#include <picofuse/dev/ssd1677.h>
#include <picofuse/sys.h>

// An SSD1677 e-paper panel, with its start-up as Waveshare's driver does it
// (waveshareteam/e-Paper, EPD_7in5_HD.c), and its window as Solomon Systech's
// datasheet has it, over the same command protocol as the DBI controllers: a
// command with /DC low and its data with /DC high. BUSY is high while the
// panel's busy.
//
// A full refresh (display mode 1) drives every pixel, from the black and white
// RAM. A partial one (display mode 2) drives only those which differ between
// it and the "red" RAM, which a black and white panel doesn't show, and which
// holds what's on the panel: so after each refresh, what was sent is written
// there too. A partial refresh sends only the rows which were redrawn, to both.

///////////////////////////////////////////////////////////////////////////////
// CONSTANTS

// Commands
#define SSD1677_DRIVER_OUTPUT 0x01u // gates, and their scan
#define SSD1677_SOFT_START 0x0Cu    // booster soft start
#define SSD1677_DEEP_SLEEP 0x10u
#define SSD1677_DATA_ENTRY 0x11u // the order the RAM's written in
#define SSD1677_SW_RESET 0x12u
#define SSD1677_TEMP_SENSOR 0x18u
#define SSD1677_ACTIVATE 0x20u // runs the update control 2 sequence
#define SSD1677_UPDATE_CTRL2 0x22u
#define SSD1677_WRITE_BW 0x24u  // the black and white RAM, what's shown
#define SSD1677_WRITE_RED 0x26u // the red RAM, what was shown
#define SSD1677_BORDER 0x3Cu
#define SSD1677_RAM_X 0x44u // the window, start and end
#define SSD1677_RAM_Y 0x45u
#define SSD1677_AUTO_RED 0x46u // fills the red RAM
#define SSD1677_AUTO_BW 0x47u  // fills the black and white RAM
#define SSD1677_RAM_X_COUNT 0x4Eu
#define SSD1677_RAM_Y_COUNT 0x4Fu

// Update control 2: the temperature and waveform loaded, at start-up, and a
// full or partial refresh, with the temperature, and the clock and analog on
// and off again
#define SSD1677_UPDATE_LOAD 0xB1u
#define SSD1677_UPDATE_FULL 0xF7u
#define SSD1677_UPDATE_PARTIAL 0xFFu

// Data entry: X and Y up, a row at a time
#define SSD1677_DATA_ENTRY_XY_UP 0x03u

// How long the panel can be busy: a reset or a command, and a refresh
#define SSD1677_READY_TIMEOUT_MS 1000u
#define SSD1677_REFRESH_TIMEOUT_MS 10000u

///////////////////////////////////////////////////////////////////////////////
// TYPES

struct dev_ssd1677_t {
  _dev_dbi_t dbi; // the command protocol, and the panel's size
  hw_gpio_t *busy_pin;
  bool rotated; // by 180 degrees
  uint8_t partial;
};

// The frame: a row at a time, the leftmost pixel in the first byte's most
// significant bit, and 1 white, which is PIX_FMT_MONO's: rotated by 180
// degrees, it's reversed, byte by byte and bit by bit, in place, while it's
// sent
typedef struct {
  dev_ssd1677_t *ssd1677;
  uint8_t *shadow;
  size_t stride, bytes;
  bool sent;      // a refresh is running, of the shadow, as it was sent
  uint16_t y, rows; // the rows it sent, in the panel's order
  bool synced;    // the red RAM has what's on the panel, for a partial refresh
  uint8_t since;  // partial refreshes since the last full one
  bool failed;    // a refresh couldn't be sent, so it's drawn again
} _dev_ssd1677_display_t;

typedef struct {
  _dev_ssd1677_display_t *d;
} _dev_ssd1677_ctx_t;

_Static_assert(sizeof(_dev_ssd1677_ctx_t) <= PIX_DISPLAY_CONTEXT_SIZE,
               "_dev_ssd1677_ctx_t exceeds PIX_DISPLAY_CONTEXT_SIZE");

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

static bool _ssd1677_busy(const dev_ssd1677_t *ssd1677) { return hw_gpio_get(ssd1677->busy_pin); }

// Waits for the panel not to be busy, for up to a timeout, and returns whether
// it isn't
static bool _ssd1677_wait(const dev_ssd1677_t *ssd1677, uint32_t timeout_ms) {
  uint64_t start = sys_timestamp_ms();
  while (_ssd1677_busy(ssd1677)) {
    if (sys_timestamp_ms() - start >= timeout_ms) {
      return false;
    }
    sys_sleep_ms(1);
  }
  return true;
}

static bool _ssd1677_command(dev_ssd1677_t *ssd1677, uint8_t cmd, const uint8_t *data, size_t n) {
  return _dev_dbi_command(&ssd1677->dbi, cmd, data, n);
}

// A command, and waiting for the panel
static bool _ssd1677_command_wait(dev_ssd1677_t *ssd1677, uint8_t cmd, const uint8_t *data,
                                  size_t n) {
  return _ssd1677_command(ssd1677, cmd, data, n) &&
         _ssd1677_wait(ssd1677, SSD1677_READY_TIMEOUT_MS);
}

// A 10-bit address, low byte first
static void _ssd1677_address(uint8_t *out, uint16_t value) {
  out[0] = (uint8_t)value;
  out[1] = (uint8_t)(value >> 8);
}

// Reset, both RAMs white, the panel's size and the window over it, and its
// temperature and waveform loaded
static bool _ssd1677_setup(dev_ssd1677_t *ssd1677) {
  uint16_t w = ssd1677->dbi.size.w, h = ssd1677->dbi.size.h;
  static const uint8_t fill_white = 0xF7; // the whole RAM, starting with 1
  static const uint8_t soft_start[] = {0xAE, 0xC7, 0xC3, 0xC0, 0x40};
  static const uint8_t data_entry = SSD1677_DATA_ENTRY_XY_UP;
  static const uint8_t border = 0x05;
  static const uint8_t temp_sensor = 0x80; // internal
  static const uint8_t load = SSD1677_UPDATE_LOAD;
  uint8_t driver_output[3] = {0}; // its gates, from G0, scanned in order
  uint8_t ram_x[4] = {0}, ram_y[4] = {0};
  _ssd1677_address(driver_output, (uint16_t)(h - 1));
  _ssd1677_address(ram_x + 2, (uint16_t)(w - 1));
  _ssd1677_address(ram_y + 2, (uint16_t)(h - 1));
  return _ssd1677_command_wait(ssd1677, SSD1677_SW_RESET, NULL, 0) &&
         _ssd1677_command_wait(ssd1677, SSD1677_AUTO_RED, &fill_white, 1) &&
         _ssd1677_command_wait(ssd1677, SSD1677_AUTO_BW, &fill_white, 1) &&
         _ssd1677_command(ssd1677, SSD1677_SOFT_START, soft_start, sizeof(soft_start)) &&
         _ssd1677_command(ssd1677, SSD1677_DRIVER_OUTPUT, driver_output, sizeof(driver_output)) &&
         _ssd1677_command(ssd1677, SSD1677_DATA_ENTRY, &data_entry, 1) &&
         _ssd1677_command(ssd1677, SSD1677_RAM_X, ram_x, sizeof(ram_x)) &&
         _ssd1677_command(ssd1677, SSD1677_RAM_Y, ram_y, sizeof(ram_y)) &&
         _ssd1677_command(ssd1677, SSD1677_BORDER, &border, 1) &&
         _ssd1677_command(ssd1677, SSD1677_TEMP_SENSOR, &temp_sensor, 1) &&
         _ssd1677_command(ssd1677, SSD1677_UPDATE_CTRL2, &load, 1) &&
         _ssd1677_command_wait(ssd1677, SSD1677_ACTIVATE, NULL, 0);
}

// Writes rows of the frame to one of the RAMs, from the start of the first
static bool _ssd1677_write(dev_ssd1677_t *ssd1677, uint8_t ram, const _dev_ssd1677_display_t *d) {
  static const uint8_t x[] = {0x00, 0x00};
  uint8_t y[2];
  _ssd1677_address(y, d->y);
  return _ssd1677_command(ssd1677, SSD1677_RAM_X_COUNT, x, sizeof(x)) &&
         _ssd1677_command(ssd1677, SSD1677_RAM_Y_COUNT, y, sizeof(y)) &&
         _ssd1677_command(ssd1677, ram, d->shadow + (size_t)d->y * d->stride,
                          (size_t)d->rows * d->stride);
}

static uint8_t _ssd1677_reverse_bits(uint8_t b) {
  b = (uint8_t)((b & 0xF0u) >> 4 | (b & 0x0Fu) << 4);
  b = (uint8_t)((b & 0xCCu) >> 2 | (b & 0x33u) << 2);
  return (uint8_t)((b & 0xAAu) >> 1 | (b & 0x55u) << 1);
}

// Rotates a frame by 180 degrees, in place, which a second time undoes
static void _ssd1677_rotate(uint8_t *frame, size_t bytes) {
  for (size_t i = 0, j = bytes - 1; i < j; i++, j--) {
    uint8_t t = frame[i];
    frame[i] = _ssd1677_reverse_bits(frame[j]);
    frame[j] = _ssd1677_reverse_bits(t);
  }
  if (bytes % 2 != 0) {
    frame[bytes / 2] = _ssd1677_reverse_bits(frame[bytes / 2]);
  }
}

///////////////////////////////////////////////////////////////////////////////
// DISPLAY

static _dev_ssd1677_display_t *_ssd1677_get(pix_display_t *display) {
  _PIX_DISPLAY_LOCK();
  _dev_ssd1677_display_t *d = ((_dev_ssd1677_ctx_t *)_pix_display_context(display))->d;
  _PIX_DISPLAY_UNLOCK();
  return d;
}

static pix_bitmap_t *_ssd1677_lock(pix_display_t *display) {
  _dev_ssd1677_display_t *d = _ssd1677_get(display);
  if (d == NULL) {
    return NULL;
  }
  display->bitmap.data = d->shadow;
  display->bitmap.stride = d->stride;
  return &display->bitmap;
}

// The bitmap, in the panel's order, and a refresh, full or partial, which the
// panel's busy for until it's done. It stays in the panel's order until then,
// for the red RAM. A partial one sends the rows which were redrawn, turned
// over with the bitmap if it's rotated.
static void _ssd1677_unlock(pix_display_t *display) {
  _dev_ssd1677_display_t *d = _ssd1677_get(display);
  if (d == NULL) {
    return;
  }
  dev_ssd1677_t *ssd1677 = d->ssd1677;
  bool partial = d->synced && d->since < ssd1677->partial;
  uint8_t update = partial ? SSD1677_UPDATE_PARTIAL : SSD1677_UPDATE_FULL;
  uint16_t h = ssd1677->dbi.size.h;
  d->y = 0, d->rows = h;
  if (partial) {
    d->y = (uint16_t)display->drawn_origin.y;
    d->rows = display->drawn_size.h;
    if (ssd1677->rotated) {
      d->y = (uint16_t)(h - d->y - d->rows);
    }
  }
  if (ssd1677->rotated) {
    _ssd1677_rotate(d->shadow, d->bytes);
  }
  d->sent = true;
  d->synced = false; // until the red RAM's written, after the refresh
  d->failed = !(_ssd1677_write(ssd1677, SSD1677_WRITE_BW, d) &&
                _ssd1677_command(ssd1677, SSD1677_UPDATE_CTRL2, &update, 1) &&
                _ssd1677_command(ssd1677, SSD1677_ACTIVATE, NULL, 0));
  d->since = partial ? (uint8_t)(d->since + 1) : 0;
}

// Ready once the panel isn't busy: then what was sent is written to the red
// RAM, for a partial refresh next, and the bitmap's back in its own order. One
// which failed is drawn again.
static bool _ssd1677_poll(pix_display_t *display) {
  _dev_ssd1677_display_t *d = _ssd1677_get(display);
  if (d == NULL || _ssd1677_busy(d->ssd1677)) {
    return false;
  }
  if (d->sent) {
    d->sent = false;
    d->synced = !d->failed && _ssd1677_write(d->ssd1677, SSD1677_WRITE_RED, d);
    if (d->ssd1677->rotated) {
      _ssd1677_rotate(d->shadow, d->bytes);
    }
  }
  if (d->failed) {
    d->failed = false;
    pix_display_invalidate_all(display);
  }
  return true;
}

static void _ssd1677_free(_dev_ssd1677_display_t *d) {
  if (d == NULL) {
    return;
  }
  _ssd1677_wait(d->ssd1677, SSD1677_REFRESH_TIMEOUT_MS);
  sys_free(d->shadow);
  sys_free(d);
}

static void _ssd1677_deinit(pix_display_t *display) {
  _dev_ssd1677_ctx_t *ctx = _pix_display_context(display);
  _PIX_DISPLAY_LOCK();
  _dev_ssd1677_display_t *d = ctx->d;
  ctx->d = NULL;
  _PIX_DISPLAY_UNLOCK();
  _ssd1677_free(d);
}

static const pix_display_ops_t _ssd1677_ops = {
    .lock = _ssd1677_lock,
    .unlock = _ssd1677_unlock,
    .poll = _ssd1677_poll,
    .deinit = _ssd1677_deinit,
};

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

dev_ssd1677_t *dev_ssd1677_init(hw_deviceio_t *device, hw_gpio_t *dc_pin, hw_gpio_t *rst_pin,
                                hw_gpio_t *busy_pin, const dev_ssd1677_config_t *config) {
  dev_ssd1677_config_t c = config == NULL ? (dev_ssd1677_config_t){0} : *config;
  uint16_t w = c.width == 0 ? DEV_SSD1677_WIDTH : c.width;
  uint16_t h = c.height == 0 ? DEV_SSD1677_HEIGHT : c.height;
  if (device == NULL || dc_pin == NULL || busy_pin == NULL || w > DEV_SSD1677_MAX_WIDTH ||
      w % 8 != 0 || h > DEV_SSD1677_MAX_HEIGHT || (c.rotation != 0 && c.rotation != 180)) {
    return NULL;
  }
  dev_ssd1677_t *ssd1677 = sys_calloc(1, sizeof(*ssd1677));
  if (ssd1677 == NULL) {
    return NULL;
  }
  ssd1677->dbi = (_dev_dbi_t){
      .device = device, .dc_pin = dc_pin, .rst_pin = rst_pin, .size = {.w = w, .h = h}};
  ssd1677->busy_pin = busy_pin;
  ssd1677->rotated = c.rotation == 180;
  ssd1677->partial = c.partial;

  // BUSY's pulled down, so without a panel it isn't busy, rather than waited for
  hw_gpio_set_mode(dc_pin, hw_gpio_output);
  hw_gpio_set_mode(busy_pin, hw_gpio_pulldown);
  if (rst_pin != NULL) {
    hw_gpio_set_mode(rst_pin, hw_gpio_output);
    hw_gpio_set(rst_pin, false);
    sys_sleep_ms(10);
    hw_gpio_set(rst_pin, true);
    sys_sleep_ms(10);
  }
  if (!_ssd1677_wait(ssd1677, SSD1677_READY_TIMEOUT_MS) || !_ssd1677_setup(ssd1677)) {
    sys_free(ssd1677);
    return NULL;
  }
  return ssd1677;
}

void dev_ssd1677_deinit(dev_ssd1677_t *ssd1677) {
  if (ssd1677 == NULL) {
    return;
  }
  static const uint8_t sleep = 0x01; // deep sleep 1, which keeps the RAM
  if (_ssd1677_wait(ssd1677, SSD1677_REFRESH_TIMEOUT_MS)) {
    _ssd1677_command(ssd1677, SSD1677_DEEP_SLEEP, &sleep, 1);
  }
  sys_free(ssd1677);
}

void dev_ssd1677_size(const dev_ssd1677_t *ssd1677, pix_size_t *out_size) {
  if (ssd1677 != NULL && out_size != NULL) {
    *out_size = ssd1677->dbi.size;
  }
}

bool dev_ssd1677_busy(const dev_ssd1677_t *ssd1677) {
  return ssd1677 != NULL && _ssd1677_busy(ssd1677);
}

pix_display_t *dev_ssd1677_display(dev_ssd1677_t *ssd1677) {
  if (ssd1677 == NULL) {
    return NULL;
  }
  _dev_ssd1677_display_t *d = sys_calloc(1, sizeof(_dev_ssd1677_display_t));
  if (d == NULL) {
    return NULL;
  }
  pix_size_t size = ssd1677->dbi.size;
  d->ssd1677 = ssd1677;
  d->stride = size.w / 8u;
  d->bytes = d->stride * size.h;
  d->shadow = sys_calloc(size.h, d->stride);
  if (d->shadow == NULL) {
    sys_free(d);
    return NULL;
  }
  pix_display_t *display = _pix_display_alloc(&_ssd1677_ops, size, PIX_FMT_MONO);
  if (display == NULL) {
    sys_free(d->shadow);
    sys_free(d);
    return NULL;
  }
  _PIX_DISPLAY_LOCK();
  ((_dev_ssd1677_ctx_t *)_pix_display_context(display))->d = d;
  _PIX_DISPLAY_UNLOCK();
  return display;
}

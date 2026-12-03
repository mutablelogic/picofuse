#include "../../pix/private.h"
#include "../dbi/dbi.h"
#include <picofuse/dev/ssd1677.h>
#include <picofuse/sys.h>

// An SSD1677 e-paper panel, with its start-up and refresh as Waveshare's driver
// does them (waveshareteam/e-Paper, EPD_7in5_HD.c), over the same command
// protocol as the DBI controllers: a command with /DC low and its data with /DC
// high. BUSY is high while the panel's busy.

///////////////////////////////////////////////////////////////////////////////
// CONSTANTS

// Commands
#define SSD1677_DRIVER_OUTPUT 0x01u // gates, and their scan
#define SSD1677_SOFT_START 0x0Cu    // booster soft start
#define SSD1677_DEEP_SLEEP 0x10u
#define SSD1677_DATA_ENTRY 0x11u    // the order the RAM's written in
#define SSD1677_SW_RESET 0x12u
#define SSD1677_TEMP_SENSOR 0x18u
#define SSD1677_ACTIVATE 0x20u      // runs the update control 2 sequence
#define SSD1677_UPDATE_CTRL2 0x22u
#define SSD1677_WRITE_BW 0x24u      // the black and white RAM
#define SSD1677_BORDER 0x3Cu
#define SSD1677_RAM_X 0x44u         // the window, start and end
#define SSD1677_RAM_Y 0x45u
#define SSD1677_AUTO_RED 0x46u      // fills the red RAM
#define SSD1677_AUTO_BW 0x47u       // fills the black and white RAM
#define SSD1677_RAM_X_COUNT 0x4Eu
#define SSD1677_RAM_Y_COUNT 0x4Fu

// Update control 2: the temperature and waveform loaded, at start-up, and a
// full refresh, with the clock and analog on and off again
#define SSD1677_UPDATE_LOAD 0xB1u
#define SSD1677_UPDATE_FULL 0xF7u

// The frame: a row of 880 pixels at a time, 110 bytes, the leftmost pixel in
// the first byte's most significant bit, and 1 white, which is PIX_FMT_MONO's
#define SSD1677_STRIDE (DEV_SSD1677_WIDTH / 8u)

// How long the panel can be busy: a reset or a command, and a refresh
#define SSD1677_READY_TIMEOUT_MS 1000u
#define SSD1677_REFRESH_TIMEOUT_MS 10000u

///////////////////////////////////////////////////////////////////////////////
// TYPES

struct dev_ssd1677_t {
  _dev_dbi_t dbi; // the command protocol
  hw_gpio_t *busy_pin;
};

typedef struct {
  dev_ssd1677_t *ssd1677;
  uint8_t *shadow; // PIX_FMT_MONO, row by row, the panel's own order
  bool failed;     // a refresh couldn't be sent, so it's drawn again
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

// Reset, both RAMs white, the panel's settings, and its temperature and
// waveform loaded, as Waveshare's EPD_7IN5_HD_Init() does
static bool _ssd1677_setup(dev_ssd1677_t *ssd1677) {
  static const uint8_t fill_white = 0xF7; // the whole RAM, starting with 1
  static const uint8_t soft_start[] = {0xAE, 0xC7, 0xC3, 0xC0, 0x40};
  static const uint8_t driver_output[] = {0xAF, 0x02, 0x01};
  static const uint8_t data_entry = 0x01;            // X up, Y down
  static const uint8_t ram_x[] = {0x00, 0x00, 0x6F, 0x03}; // 0 to 879
  static const uint8_t ram_y[] = {0xFF, 0x03, 0x00, 0x00};
  static const uint8_t border = 0x05;
  static const uint8_t temp_sensor = 0x80; // internal
  static const uint8_t load = SSD1677_UPDATE_LOAD;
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
  display->bitmap.stride = SSD1677_STRIDE;
  return &display->bitmap;
}

// The bitmap, which is in the panel's order already, and a full refresh, which
// the panel's busy for until it's done
static void _ssd1677_unlock(pix_display_t *display) {
  _dev_ssd1677_display_t *d = _ssd1677_get(display);
  if (d == NULL) {
    return;
  }
  static const uint8_t origin[] = {0x00, 0x00};
  static const uint8_t full = SSD1677_UPDATE_FULL;
  dev_ssd1677_t *ssd1677 = d->ssd1677;
  d->failed =
      !(_ssd1677_command(ssd1677, SSD1677_RAM_X_COUNT, origin, sizeof(origin)) &&
        _ssd1677_command(ssd1677, SSD1677_RAM_Y_COUNT, origin, sizeof(origin)) &&
        _ssd1677_command(ssd1677, SSD1677_WRITE_BW, d->shadow,
                         (size_t)SSD1677_STRIDE * DEV_SSD1677_HEIGHT) &&
        _ssd1677_command(ssd1677, SSD1677_UPDATE_CTRL2, &full, 1) &&
        _ssd1677_command(ssd1677, SSD1677_ACTIVATE, NULL, 0));
}

// Ready once the panel isn't busy, when one which failed is drawn again
static bool _ssd1677_poll(pix_display_t *display) {
  _dev_ssd1677_display_t *d = _ssd1677_get(display);
  if (d == NULL || _ssd1677_busy(d->ssd1677)) {
    return false;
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
                                hw_gpio_t *busy_pin) {
  if (device == NULL || dc_pin == NULL || busy_pin == NULL) {
    return NULL;
  }
  dev_ssd1677_t *ssd1677 = sys_calloc(1, sizeof(*ssd1677));
  if (ssd1677 == NULL) {
    return NULL;
  }
  ssd1677->dbi = (_dev_dbi_t){.device = device,
                              .dc_pin = dc_pin,
                              .rst_pin = rst_pin,
                              .size = {.w = DEV_SSD1677_WIDTH, .h = DEV_SSD1677_HEIGHT}};
  ssd1677->busy_pin = busy_pin;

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
  d->ssd1677 = ssd1677;
  d->shadow = sys_calloc(DEV_SSD1677_HEIGHT, SSD1677_STRIDE);
  if (d->shadow == NULL) {
    sys_free(d);
    return NULL;
  }
  pix_display_t *display = _pix_display_alloc(
      &_ssd1677_ops, (pix_size_t){.w = DEV_SSD1677_WIDTH, .h = DEV_SSD1677_HEIGHT}, PIX_FMT_MONO);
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

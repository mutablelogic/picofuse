#include "../dbi/dbi.h"
#include <picofuse/dev/st7789.h>
#include <picofuse/sys.h>

///////////////////////////////////////////////////////////////////////////////
// CONSTANTS

// The controller's memory, which a smaller panel sits within
#define ST7789_MEMORY_WIDTH 240u
#define ST7789_MEMORY_HEIGHT 320u

// Commands - see the ST7789 datasheet, section 9
#define ST7789_SWRESET 0x01u
#define ST7789_SLPOUT 0x11u
#define ST7789_INVON 0x21u
#define ST7789_DISPON 0x29u
#define ST7789_TEON 0x35u
#define ST7789_MADCTL 0x36u
#define ST7789_COLMOD 0x3Au
#define ST7789_RAMCTRL 0xB0u
#define ST7789_PORCTRL 0xB2u
#define ST7789_GCTRL 0xB7u
#define ST7789_VCOMS 0xBBu
#define ST7789_LCMCTRL 0xC0u
#define ST7789_VDVVRHEN 0xC2u
#define ST7789_VRHS 0xC3u
#define ST7789_VDVS 0xC4u
#define ST7789_FRCTRL2 0xC6u
#define ST7789_PWCTRL1 0xD0u
#define ST7789_GMCTRP1 0xE0u
#define ST7789_GMCTRN1 0xE1u

// Memory data access control (36h): row and column order, and exchange
#define ST7789_MADCTL_MY 0x80u
#define ST7789_MADCTL_MX 0x40u
#define ST7789_MADCTL_MV 0x20u
#define ST7789_MADCTL_ML 0x10u // refreshed from the bottom

// 16 bits a pixel
#define ST7789_COLMOD_RGB565 0x05u

///////////////////////////////////////////////////////////////////////////////
// TYPES

struct dev_st7789_t {
  _dev_dbi_t dbi;
};

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

// The panels whose place in the controller's memory is known: a Pico Display
// Pack's, and one which fills it. Others, such as 240x240 panels, sit
// differently from one to another (see Pimoroni's driver), so are refused
// until they're described.
static bool _st7789_known(uint16_t w, uint16_t h) {
  return (w == 135 && h == 240) || (w == ST7789_MEMORY_WIDTH && h == ST7789_MEMORY_HEIGHT);
}

// The memory access control bits for a rotation, the size it has then, and
// where the panel sits in the controller's memory, which for a known panel is
// centred, the remainder of an odd margin going after it in portrait and
// before it in landscape, as on a Pico Display Pack
static bool _st7789_rotation(const dev_st7789_config_t *config, uint8_t *madctl,
                             pix_size_t *size, uint16_t *x_offset, uint16_t *y_offset) {
  uint16_t w = config->width, h = config->height;
  uint16_t margin_x = (uint16_t)(ST7789_MEMORY_WIDTH - w);
  uint16_t margin_y = (uint16_t)(ST7789_MEMORY_HEIGHT - h);
  switch (config->rotation) {
  case 0:
    *madctl = 0;
    *size = (pix_size_t){.w = w, .h = h};
    *x_offset = margin_x / 2;
    *y_offset = margin_y / 2;
    return true;
  case 90:
    *madctl = ST7789_MADCTL_MX | ST7789_MADCTL_MV;
    *size = (pix_size_t){.w = h, .h = w};
    *x_offset = margin_y / 2;
    *y_offset = (uint16_t)(margin_x - margin_x / 2);
    return true;
  case 180:
    *madctl = ST7789_MADCTL_MX | ST7789_MADCTL_MY;
    *size = (pix_size_t){.w = w, .h = h};
    *x_offset = (uint16_t)(margin_x - margin_x / 2);
    *y_offset = (uint16_t)(margin_y - margin_y / 2);
    return true;
  case 270:
    *madctl = ST7789_MADCTL_MY | ST7789_MADCTL_MV;
    *size = (pix_size_t){.w = h, .h = w};
    *x_offset = (uint16_t)(margin_y - margin_y / 2);
    *y_offset = margin_x / 2;
    return true;
  default:
    return false;
  }
}

// The tearing signal's callback: the start of a refresh
static void _st7789_te(hw_gpio_t *gpio, hw_gpio_event_t event, void *userdata) {
  (void)gpio;
  if ((event & hw_gpio_rising) != 0) {
    sys_atomic_set(&((_dev_dbi_t *)userdata)->te, 1);
  }
}

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

// Writes a command whose arguments are a string's bytes
static bool _st7789_set(_dev_dbi_t *dbi, uint8_t cmd, const char *args, size_t argc) {
  return _dev_dbi_command(dbi, cmd, (const uint8_t *)args, argc);
}

// The panel's voltages, porch and gamma, which depend on the panel: from
// Pimoroni's ST7789 driver (pimoroni-pico, drivers/st7789, MIT licence), for
// the 240x240, 320x240 and 240x135 panels it knows. It refreshes at 60 Hz, or,
// for a 240x320 panel synchronised with its tearing signal, at 39 Hz, which is
// more slowly than a whole screen's written at 62.5 MHz.
static bool _st7789_panel(_dev_dbi_t *dbi, uint16_t w, uint16_t h) {
  bool slow = dbi->te_pin != NULL && w == ST7789_MEMORY_WIDTH && h == ST7789_MEMORY_HEIGHT;
  bool ok = _st7789_set(dbi, ST7789_PORCTRL, "\x0c\x0c\x00\x33\x33", 5) &&
            _st7789_set(dbi, ST7789_LCMCTRL, "\x2c", 1) &&
            _st7789_set(dbi, ST7789_VDVVRHEN, "\x01", 1) &&
            _st7789_set(dbi, ST7789_VRHS, "\x12", 1) &&
            _st7789_set(dbi, ST7789_VDVS, "\x20", 1) &&
            _st7789_set(dbi, ST7789_PWCTRL1, "\xa4\xa1", 2) &&
            _st7789_set(dbi, ST7789_FRCTRL2, slow ? "\x1f" : "\x0f", 1) &&
            _st7789_set(dbi, ST7789_RAMCTRL, "\x00\xc0", 2);
  if (w == 240 && h == 240) {
    ok = ok && _st7789_set(dbi, ST7789_GCTRL, "\x14", 1) &&
         _st7789_set(dbi, ST7789_VCOMS, "\x37", 1) &&
         _st7789_set(dbi, ST7789_GMCTRP1,
                     "\xD0\x04\x0D\x11\x13\x2B\x3F\x54\x4C\x18\x0D\x0B\x1F\x23", 14) &&
         _st7789_set(dbi, ST7789_GMCTRN1,
                     "\xD0\x04\x0C\x11\x13\x2C\x3F\x44\x51\x2F\x1F\x1F\x20\x23", 14);
  } else if (w == 240 && h == 320) {
    ok = ok && _st7789_set(dbi, ST7789_GCTRL, "\x35", 1) &&
         _st7789_set(dbi, ST7789_VCOMS, "\x1f", 1) &&
         _st7789_set(dbi, ST7789_GMCTRP1,
                     "\xD0\x08\x11\x08\x0C\x15\x39\x33\x50\x36\x13\x14\x29\x2D", 14) &&
         _st7789_set(dbi, ST7789_GMCTRN1,
                     "\xD0\x08\x10\x08\x06\x06\x39\x44\x51\x0B\x16\x14\x2F\x31", 14);
  } else if (w == 135 && h == 240) {
    ok = ok && _st7789_set(dbi, ST7789_VRHS, "\x00", 1) &&
         _st7789_set(dbi, ST7789_GCTRL, "\x75", 1) &&
         _st7789_set(dbi, ST7789_VCOMS, "\x3D", 1) && _st7789_set(dbi, 0xD6, "\xa1", 1) &&
         _st7789_set(dbi, ST7789_GMCTRP1,
                     "\x70\x04\x08\x09\x09\x05\x2A\x33\x41\x07\x13\x13\x29\x2f", 14) &&
         _st7789_set(dbi, ST7789_GMCTRN1,
                     "\x70\x03\x09\x0A\x09\x06\x2B\x34\x41\x07\x12\x14\x28\x2E", 14);
  }
  return ok;
}

dev_st7789_t *dev_st7789_init(hw_deviceio_t *device, hw_gpio_t *cs_pin, hw_gpio_t *dc_pin,
                              hw_gpio_t *rst_pin, const dev_st7789_config_t *config) {
  if (device == NULL || cs_pin == NULL || dc_pin == NULL || config == NULL ||
      !_st7789_known(config->width, config->height)) {
    return NULL;
  }
  uint8_t madctl;
  pix_size_t size;
  uint16_t x_offset, y_offset;
  if (!_st7789_rotation(config, &madctl, &size, &x_offset, &y_offset)) {
    return NULL;
  }

  // Synchronised with its tearing signal, the pixels are sent in the order the
  // panel refreshes: it doesn't exchange rows and columns itself, as they'd
  // cross its refresh, so they're sent transposed, and with its rows mirrored
  // it refreshes from the bottom. The mirroring's then of the panel's own
  // rows and columns, at the offsets they have in portrait.
  bool transpose = false;
  if (config->te_pin != NULL) {
    if ((madctl & ST7789_MADCTL_MV) != 0) {
      uint16_t margin_x = (uint16_t)(ST7789_MEMORY_WIDTH - config->width);
      uint16_t margin_y = (uint16_t)(ST7789_MEMORY_HEIGHT - config->height);
      madctl &= (uint8_t)~ST7789_MADCTL_MV;
      transpose = true;
      x_offset = (madctl & ST7789_MADCTL_MX) != 0 ? (uint16_t)(margin_x - margin_x / 2)
                                                  : margin_x / 2;
      y_offset = (madctl & ST7789_MADCTL_MY) != 0 ? (uint16_t)(margin_y - margin_y / 2)
                                                  : margin_y / 2;
    }
    if ((madctl & ST7789_MADCTL_MY) != 0) {
      madctl |= ST7789_MADCTL_ML;
    }
  }

  dev_st7789_t *st7789 = sys_calloc(1, sizeof(*st7789));
  if (st7789 == NULL) {
    return NULL;
  }
  _dev_dbi_t *dbi = &st7789->dbi;
  *dbi = (_dev_dbi_t){.device = device,
                      .cs_pin = cs_pin,
                      .dc_pin = dc_pin,
                      .rst_pin = rst_pin,
                      .te_pin = config->te_pin,
                      .size = size,
                      .transpose = transpose,
                      .x_offset = x_offset,
                      .y_offset = y_offset};

  hw_gpio_set_mode(dc_pin, hw_gpio_output);
  if (config->te_pin != NULL) {
    hw_gpio_set_mode(config->te_pin, hw_gpio_input);
  }
  if (cs_pin != NULL) {
    hw_gpio_set_mode(cs_pin, hw_gpio_output);
    hw_gpio_set(cs_pin, true);
  }
  if (rst_pin != NULL) {
    hw_gpio_set_mode(rst_pin, hw_gpio_output);
    hw_gpio_set(rst_pin, false);
    sys_sleep_ms(10);
    hw_gpio_set(rst_pin, true);
  } else if (!_dev_dbi_command(dbi, ST7789_SWRESET, NULL, 0)) {
    sys_free(st7789);
    return NULL;
  }
  sys_sleep_ms(150);

  // Its tearing signal, at each vertical blank, 16-bit pixels, the panel's settings, inverted, as these
  // panels' colours are, out of sleep, on, and the rotation, as Pimoroni's
  // driver starts it
  uint8_t colmod = ST7789_COLMOD_RGB565;
  uint8_t te_mode = 0; // vertical blanks only
  bool ok = _dev_dbi_command(dbi, ST7789_TEON, &te_mode, 1) &&
            _dev_dbi_command(dbi, ST7789_COLMOD, &colmod, 1) &&
            _st7789_panel(dbi, config->width, config->height) &&
            _dev_dbi_command(dbi, ST7789_INVON, NULL, 0) &&
            _dev_dbi_command(dbi, ST7789_SLPOUT, NULL, 0) &&
            _dev_dbi_command(dbi, ST7789_DISPON, NULL, 0);
  sys_sleep_ms(100);
  ok = ok && _dev_dbi_command(dbi, ST7789_MADCTL, &madctl, 1);
  if (!ok) {
    sys_free(st7789);
    return NULL;
  }
  // The tearing signal's rising edges, which a display waits for
  if (config->te_pin != NULL &&
      !hw_gpio_set_callback(config->te_pin, _st7789_te, &st7789->dbi)) {
    sys_free(st7789);
    return NULL;
  }
  return st7789;
}

void dev_st7789_deinit(dev_st7789_t *st7789) {
  if (st7789 != NULL && st7789->dbi.te_pin != NULL) {
    hw_gpio_set_callback(st7789->dbi.te_pin, NULL, NULL);
  }
  sys_free(st7789);
}

///////////////////////////////////////////////////////////////////////////////
// METHODS

void dev_st7789_size(const dev_st7789_t *st7789, pix_size_t *out_size) {
  if (st7789 != NULL && out_size != NULL) {
    *out_size = st7789->dbi.size;
  }
}

bool dev_st7789_write(dev_st7789_t *st7789, pix_point_t origin, const pix_bitmap_t *bitmap) {
  return st7789 != NULL && _dev_dbi_write(&st7789->dbi, origin, bitmap);
}

pix_display_t *dev_st7789_display(dev_st7789_t *st7789) {
  return st7789 == NULL ? NULL : _dev_dbi_display(&st7789->dbi);
}

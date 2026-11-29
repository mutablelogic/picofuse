#include "private.h"
#include <picofuse/dev/ili9341.h>
#include <picofuse/sys.h>

///////////////////////////////////////////////////////////////////////////////
// TYPES


///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

// One command byte (/DC low) and its arguments (/DC high)
static bool _ili9341_write_command(dev_ili9341_t *ili9341, uint8_t cmd,
                                   const uint8_t *args, size_t argc) {
  return _dev_dbi_command(&ili9341->dbi, cmd, args, argc);
}

static void _ili9341_reset(dev_ili9341_t *ili9341) {
  if (ili9341->dbi.rst_pin != NULL) {
    hw_gpio_set(ili9341->dbi.rst_pin, false);
    sys_sleep_ms(ILI9341_RESET_PULSE_MS);
    hw_gpio_set(ili9341->dbi.rst_pin, true);
    sys_sleep_ms(ILI9341_RESET_SETTLE_MS);
    return;
  }
  _ili9341_write_command(ili9341, ILI9341_SWRESET, NULL, 0);
  sys_sleep_ms(ILI9341_RESET_SETTLE_MS);
}

static bool _ili9341_run_initcmd(dev_ili9341_t *ili9341) {
  const uint8_t *addr = _ili9341_initcmd;
  while (*addr != 0) {
    uint8_t cmd = *addr++;
    uint8_t raw = *addr++;
    uint8_t argc = raw & ILI9341_CMD_ARGC_MASK;

    if (!_ili9341_write_command(ili9341, cmd, addr, argc)) {
      return false;
    }
    addr += argc;

    if (raw & ILI9341_CMD_DELAY_FLAG) {
      sys_sleep_ms(ILI9341_CMD_DELAY_MS);
    }
  }
  return true;
}

// Resolves a 0/90/180/270 degree rotation to its Memory Access Control
// (36h) bits and the resulting logical width/height. Returns false for
// anything else, so dev_ili9341_init() can reject it outright.
static bool _ili9341_resolve_rotation(uint16_t rotation, uint8_t *out_madctl,
                                      uint16_t *out_width,
                                      uint16_t *out_height) {
  switch (rotation) {
  case 0:
    *out_madctl = ILI9341_MADCTL_MX | ILI9341_MADCTL_BGR;
    *out_width = DEV_ILI9341_WIDTH;
    *out_height = DEV_ILI9341_HEIGHT;
    return true;
  case 90:
    *out_madctl = ILI9341_MADCTL_MV | ILI9341_MADCTL_BGR;
    *out_width = DEV_ILI9341_HEIGHT;
    *out_height = DEV_ILI9341_WIDTH;
    return true;
  case 180:
    *out_madctl = ILI9341_MADCTL_MY | ILI9341_MADCTL_BGR;
    *out_width = DEV_ILI9341_WIDTH;
    *out_height = DEV_ILI9341_HEIGHT;
    return true;
  case 270:
    *out_madctl = ILI9341_MADCTL_MX | ILI9341_MADCTL_MY | ILI9341_MADCTL_MV |
                  ILI9341_MADCTL_BGR;
    *out_width = DEV_ILI9341_HEIGHT;
    *out_height = DEV_ILI9341_WIDTH;
    return true;
  default:
    return false;
  }
}

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

void dev_ili9341_default_config(dev_ili9341_config_t *config) {
  if (config == NULL) {
    return;
  }
  config->rotation = 0;
}

dev_ili9341_t *dev_ili9341_init(hw_deviceio_t *device, hw_gpio_t *dc_pin,
                                hw_gpio_t *rst_pin,
                                const dev_ili9341_config_t *config) {
  if (device == NULL || dc_pin == NULL) {
    return NULL;
  }

  dev_ili9341_config_t resolved;
  dev_ili9341_default_config(&resolved);
  if (config != NULL) {
    resolved = *config;
  }

  uint8_t madctl = 0;
  uint16_t width = 0, height = 0;
  if (!_ili9341_resolve_rotation(resolved.rotation, &madctl, &width, &height)) {
    return NULL;
  }

  dev_ili9341_t *ili9341 = sys_calloc(1, sizeof(*ili9341));
  if (ili9341 == NULL) {
    return NULL;
  }

  ili9341->dbi.device = device;
  ili9341->dbi.dc_pin = dc_pin;
  ili9341->dbi.rst_pin = rst_pin;

  hw_gpio_set_mode(dc_pin, hw_gpio_output);
  if (rst_pin != NULL) {
    hw_gpio_set_mode(rst_pin, hw_gpio_output);
    hw_gpio_set(rst_pin, true);
  }

  _ili9341_reset(ili9341);

  if (!_ili9341_run_initcmd(ili9341) ||
      !_ili9341_write_command(ili9341, ILI9341_MADCTL, &madctl, 1)) {
    sys_free(ili9341);
    return NULL;
  }

  ili9341->dbi.size = (pix_size_t){.w = width, .h = height};
  return ili9341;
}

void dev_ili9341_deinit(dev_ili9341_t *ili9341) {
  if (ili9341 == NULL) {
    return;
  }
  sys_free(ili9341);
}

///////////////////////////////////////////////////////////////////////////////
// PROPERTIES

void dev_ili9341_size(const dev_ili9341_t *ili9341, pix_size_t *out_size) {
  if (ili9341 == NULL || out_size == NULL) {
    return;
  }
  *out_size = ili9341->dbi.size;
}

///////////////////////////////////////////////////////////////////////////////
// METHODS

bool dev_ili9341_write(dev_ili9341_t *ili9341, pix_point_t origin,
                       const pix_bitmap_t *bitmap) {
  return ili9341 != NULL && _dev_dbi_write(&ili9341->dbi, origin, bitmap);
}

pix_display_t *dev_ili9341_display(dev_ili9341_t *ili9341) {
  return ili9341 == NULL ? NULL : _dev_dbi_display(&ili9341->dbi);
}

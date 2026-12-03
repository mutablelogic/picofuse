#include "dbi.h"
#include <picofuse/sys.h>

// Linux's spidev takes 4096 bytes in one transfer by default (its bufsiz)
#define DEV_DBI_CHUNK_BYTES 4096u

// Holds the chip select, if it's the driver's
static void _dev_dbi_select(_dev_dbi_t *dbi, bool selected) {
  if (dbi->cs_pin != NULL) {
    hw_gpio_set(dbi->cs_pin, !selected);
  }
}

// A command byte (/DC low), and then its arguments (/DC high), as two
// transfers, within one chip-select if it's the driver's, as the ST7789 needs,
// or each its own pulse of the device's, which the ILI9341 takes
static bool _dev_dbi_send(_dev_dbi_t *dbi, uint8_t cmd, const uint8_t *args, size_t argc) {
  hw_gpio_set(dbi->dc_pin, false);
  if (hw_deviceio_xfr(dbi->device, &cmd, 1, 0, 0) != 1) {
    return false;
  }
  if (argc == 0) {
    return true;
  }
  hw_gpio_set(dbi->dc_pin, true);
  for (size_t sent = 0; sent < argc;) {
    size_t n = argc - sent < DEV_DBI_CHUNK_BYTES ? argc - sent : DEV_DBI_CHUNK_BYTES;
    if (hw_deviceio_xfr(dbi->device, (void *)(args + sent), n, 0, 0) != n) {
      return false;
    }
    sent += n;
  }
  return true;
}

// The device's held from a command to its arguments, so no one else's
// transfers come between them, with /DC set for the wrong one
bool _dev_dbi_command(_dev_dbi_t *dbi, uint8_t cmd, const uint8_t *args, size_t argc) {
  if (!hw_deviceio_lock(dbi->device)) {
    return false; // in an interrupt, or a callback: the pins are someone else's
  }
  _dev_dbi_select(dbi, true);
  bool ok = _dev_dbi_send(dbi, cmd, args, argc);
  _dev_dbi_select(dbi, false);
  hw_deviceio_unlock(dbi->device);
  return ok;
}

bool _dev_dbi_begin(_dev_dbi_t *dbi, uint8_t cmd) {
  if (!hw_deviceio_lock(dbi->device)) { // until _dev_dbi_end()
    return false;
  }
  _dev_dbi_select(dbi, true);
  if (!_dev_dbi_send(dbi, cmd, NULL, 0)) {
    _dev_dbi_end(dbi);
    return false;
  }
  hw_gpio_set(dbi->dc_pin, true);
  return true;
}

bool _dev_dbi_data(_dev_dbi_t *dbi, const uint8_t *data, size_t n) {
  return n == 0 || hw_deviceio_xfr(dbi->device, (void *)data, n, 0, 0) == n;
}

void _dev_dbi_end(_dev_dbi_t *dbi) {
  _dev_dbi_select(dbi, false);
  hw_deviceio_unlock(dbi->device);
}

void _dev_dbi_deselect(_dev_dbi_t *dbi) { _dev_dbi_select(dbi, false); }

bool _dev_dbi_window(_dev_dbi_t *dbi, uint16_t x, uint16_t y, uint16_t w, uint16_t h) {
  if (dbi->transpose) {
    uint16_t t = x;
    x = y, y = t, t = w, w = h, h = t;
  }
  uint16_t x0 = (uint16_t)(x + dbi->x_offset), x1 = (uint16_t)(x0 + w - 1);
  uint16_t y0 = (uint16_t)(y + dbi->y_offset), y1 = (uint16_t)(y0 + h - 1);
  uint8_t xa[4] = {(uint8_t)(x0 >> 8), (uint8_t)x0, (uint8_t)(x1 >> 8), (uint8_t)x1};
  uint8_t ya[4] = {(uint8_t)(y0 >> 8), (uint8_t)y0, (uint8_t)(y1 >> 8), (uint8_t)y1};
  if (!hw_deviceio_lock(dbi->device)) { // until _dev_dbi_end()
    return false;
  }
  bool ok = _dev_dbi_command(dbi, DEV_DBI_CASET, xa, sizeof(xa)) &&
            _dev_dbi_command(dbi, DEV_DBI_RASET, ya, sizeof(ya));
  _dev_dbi_select(dbi, true);
  hw_gpio_set(dbi->dc_pin, false);
  if (!ok) {
    _dev_dbi_end(dbi);
  }
  return ok;
}

bool _dev_dbi_set_window(_dev_dbi_t *dbi, uint16_t x, uint16_t y, uint16_t w, uint16_t h) {
  if (!_dev_dbi_window(dbi, x, y, w, h)) {
    return false;
  }
  if (!_dev_dbi_send(dbi, DEV_DBI_RAMWR, NULL, 0)) {
    _dev_dbi_end(dbi);
    return false;
  }
  hw_gpio_set(dbi->dc_pin, true);
  return true;
}

// A transposed bitmap, after its window: its columns, top to bottom, gathered
// into a buffer on the stack
static bool _dev_dbi_write_columns(_dev_dbi_t *dbi, const pix_bitmap_t *bitmap) {
  uint8_t buf[128];
  size_t n = 0;
  bool ok = true;
  for (uint16_t x = 0; ok && x < bitmap->size.w; x++) {
    const uint8_t *src = (const uint8_t *)bitmap->data + (size_t)x * 2;
    for (uint16_t y = 0; ok && y < bitmap->size.h; y++, src += bitmap->stride) {
      buf[n++] = src[0];
      buf[n++] = src[1];
      if (n == sizeof(buf)) {
        ok = hw_deviceio_xfr(dbi->device, buf, n, 0, 0) == n;
        n = 0;
      }
    }
  }
  ok = ok && (n == 0 || hw_deviceio_xfr(dbi->device, buf, n, 0, 0) == n);
  _dev_dbi_end(dbi);
  return ok;
}

// bitmap->data is sent as it is, a row at a time, in chunks spidev takes
bool _dev_dbi_write(_dev_dbi_t *dbi, pix_point_t origin, const pix_bitmap_t *bitmap) {
  if (bitmap == NULL || bitmap->fmt != PIX_FMT_RGB565 || bitmap->data == NULL ||
      origin.x < 0 || origin.y < 0 || bitmap->size.w == 0 || bitmap->size.h == 0 ||
      (uint32_t)origin.x + bitmap->size.w > dbi->size.w ||
      (uint32_t)origin.y + bitmap->size.h > dbi->size.h) {
    return false;
  }
  if (!_dev_dbi_set_window(dbi, (uint16_t)origin.x, (uint16_t)origin.y, bitmap->size.w,
                           bitmap->size.h)) {
    return false;
  }
  if (dbi->transpose) {
    return _dev_dbi_write_columns(dbi, bitmap);
  }
  size_t row_bytes = (size_t)bitmap->size.w * 2;
  for (uint16_t row = 0; row < bitmap->size.h; row++) {
    const uint8_t *src = (const uint8_t *)bitmap->data + (size_t)row * bitmap->stride;
    for (size_t sent = 0; sent < row_bytes;) {
      size_t n = row_bytes - sent < DEV_DBI_CHUNK_BYTES ? row_bytes - sent : DEV_DBI_CHUNK_BYTES;
      if (hw_deviceio_xfr(dbi->device, (void *)(src + sent), n, 0, 0) != n) {
        _dev_dbi_end(dbi);
        return false;
      }
      sent += n;
    }
  }
  _dev_dbi_end(dbi);
  return true;
}

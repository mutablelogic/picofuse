#include "../io.h"
#include <picofuse/dev/tca9555.h>
#include <picofuse/sys.h>

///////////////////////////////////////////////////////////////////////////////
// GLOBALS

// Each register is one of a pair, port 0 then port 1, which a transfer of two
// bytes covers, low byte first
#define TCA9555_REG_INPUT 0x00u
#define TCA9555_REG_OUTPUT 0x02u
#define TCA9555_REG_POLARITY 0x04u
#define TCA9555_REG_CONFIG 0x06u

///////////////////////////////////////////////////////////////////////////////
// TYPES

struct dev_tca9555_t {
  hw_deviceio_t *device;
  uint16_t outputs; // what's been written to the output registers
};

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

static bool _dev_tca9555_read16(dev_tca9555_t *tca9555, uint8_t reg, uint16_t *value) {
  uint8_t data[2];
  if (hw_deviceio_read_reg(tca9555->device, reg, data, sizeof(data),
                           DEV_IO_TIMEOUT_MS) != sizeof(data)) {
    return false;
  }
  *value = (uint16_t)(data[0] | (data[1] << 8));
  return true;
}

static bool _dev_tca9555_write16(dev_tca9555_t *tca9555, uint8_t reg, uint16_t value) {
  uint8_t data[2] = {(uint8_t)value, (uint8_t)(value >> 8)};
  return hw_deviceio_write_reg(tca9555->device, reg, data, sizeof(data),
                               DEV_IO_TIMEOUT_MS) == sizeof(data);
}

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

dev_tca9555_t *dev_tca9555_init(hw_deviceio_t *device) {
  if (device == NULL) {
    return NULL;
  }
  dev_tca9555_t *tca9555 = sys_calloc(1, sizeof(*tca9555));
  if (tca9555 == NULL) {
    return NULL;
  }
  tca9555->device = device;

  // It has no ID, so it's one if its polarity registers keep what's written,
  // which is their inverse and then what they were, as something else at its
  // address, such as an LTR559 at 0x23, won't. Its output registers are kept,
  // so setting some outputs leaves the others.
  uint16_t polarity = 0, check = 0;
  if (!_dev_tca9555_read16(tca9555, TCA9555_REG_POLARITY, &polarity) ||
      !_dev_tca9555_write16(tca9555, TCA9555_REG_POLARITY,
                            (uint16_t)~polarity) ||
      !_dev_tca9555_read16(tca9555, TCA9555_REG_POLARITY, &check) ||
      check != (uint16_t)~polarity ||
      !_dev_tca9555_write16(tca9555, TCA9555_REG_POLARITY, polarity) ||
      !_dev_tca9555_read16(tca9555, TCA9555_REG_POLARITY, &check) ||
      check != polarity ||
      !_dev_tca9555_read16(tca9555, TCA9555_REG_OUTPUT, &tca9555->outputs)) {
    sys_debugf("dev", "tca9555_init: not a TCA9555");
    sys_free(tca9555);
    return NULL;
  }
  return tca9555;
}

void dev_tca9555_deinit(dev_tca9555_t *tca9555) {
  sys_free(tca9555);
}

///////////////////////////////////////////////////////////////////////////////
// METHODS

bool dev_tca9555_configure(dev_tca9555_t *tca9555, uint16_t inputs,
                           uint16_t invert, uint16_t outputs) {
  if (tca9555 == NULL || !hw_deviceio_lock(tca9555->device)) {
    return false;
  }
  // The levels first, so a pin which becomes an output starts at its own, and
  // they're kept once they're written, whether or not the rest is
  bool ok = _dev_tca9555_write16(tca9555, TCA9555_REG_OUTPUT, outputs);
  if (ok) {
    tca9555->outputs = outputs;
  }
  ok = ok && _dev_tca9555_write16(tca9555, TCA9555_REG_POLARITY, invert) &&
       _dev_tca9555_write16(tca9555, TCA9555_REG_CONFIG, inputs);
  hw_deviceio_unlock(tca9555->device);
  return ok;
}

bool dev_tca9555_read(dev_tca9555_t *tca9555, uint16_t *value) {
  if (tca9555 == NULL || value == NULL) {
    return false;
  }
  return _dev_tca9555_read16(tca9555, TCA9555_REG_INPUT, value);
}

bool dev_tca9555_write(dev_tca9555_t *tca9555, uint16_t mask, uint16_t value) {
  if (tca9555 == NULL || !hw_deviceio_lock(tca9555->device)) {
    return false;
  }
  uint16_t outputs = (uint16_t)((tca9555->outputs & ~mask) | (value & mask));
  bool ok = _dev_tca9555_write16(tca9555, TCA9555_REG_OUTPUT, outputs);
  if (ok) {
    tca9555->outputs = outputs;
  }
  hw_deviceio_unlock(tca9555->device);
  return ok;
}

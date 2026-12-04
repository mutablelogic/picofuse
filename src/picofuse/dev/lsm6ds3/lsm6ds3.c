#include "../io.h"
#include "private.h"
#include <picofuse/dev/lsm6ds3.h>
#include <picofuse/hw.h>
#include <picofuse/sys.h>
#include <stddef.h>
#include <stdint.h>

// Registers, from the datasheet's register mapping (section 8)
#define LSM6DS3_REG_WHO_AM_I 0x0Fu
#define LSM6DS3_REG_CTRL1_XL 0x10u
#define LSM6DS3_REG_CTRL2_G 0x11u
#define LSM6DS3_REG_CTRL3_C 0x12u
#define LSM6DS3_REG_STATUS 0x1Eu
#define LSM6DS3_REG_OUT 0x20u // temperature, then gyroscope, then accelerometer

#define LSM6DS3_LEN_OUT 14u
#define LSM6DS3_CTRL3_BDU 0x40u
#define LSM6DS3_CTRL3_IF_INC 0x04u
#define LSM6DS3_CTRL3_SW_RESET 0x01u
#define LSM6DS3_CTRL2_FS_125 0x02u
#define LSM6DS3_STATUS_XLDA 0x01u
#define LSM6DS3_STATUS_GDA 0x02u

#define LSM6DS3_RATE_MAX 10u
#define LSM6DS3_RESET_WAIT_MS 1u
#define LSM6DS3_RESET_TRIES 50u
#define LSM6DS3_POLL_MS 1u
// The gyroscope's turn-on time is 35 ms in the datasheet, but its readings are
// still settling at 45 ms, and settled by 60 ms, so it's 100 ms to be sure
#define LSM6DS3_TURN_ON_MS 100u

///////////////////////////////////////////////////////////////////////////////
// TYPES

// device is not owned - see dev_lsm6ds3_init()'s header doc
struct dev_lsm6ds3_t {
  hw_deviceio_t *device;
  bool is_spi;
  uint8_t who_am_i;
  dev_lsm6ds3_config_t config;
};

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

// On SPI, an address's top bit is 1 for a read and 0 for a write, which I2C
// doesn't have, and hw_deviceio_read_reg()/write_reg() send as it is
static bool _dev_lsm6ds3_write(dev_lsm6ds3_t *lsm6ds3, uint8_t reg,
                               uint8_t value) {
  uint8_t addr = lsm6ds3->is_spi ? (reg & 0x7Fu) : reg;
  return hw_deviceio_write_reg(lsm6ds3->device, addr, &value, 1u,
                               DEV_IO_TIMEOUT_MS) == 1u;
}

static bool _dev_lsm6ds3_read(dev_lsm6ds3_t *lsm6ds3, uint8_t reg,
                              uint8_t *data, size_t len) {
  uint8_t addr = lsm6ds3->is_spi ? (reg | 0x80u) : reg;
  return hw_deviceio_read_reg(lsm6ds3->device, addr, data, len,
                              DEV_IO_TIMEOUT_MS) == len;
}

static int16_t _dev_lsm6ds3_s16(const uint8_t *data) {
  return (int16_t)((uint16_t)data[0] | (uint16_t)data[1] << 8);
}

// A data rate's period, in milliseconds, rounded up, or 0 for off
static uint32_t _dev_lsm6ds3_period_ms(dev_lsm6ds3_rate_t rate) {
  static const uint8_t periods[LSM6DS3_RATE_MAX + 1] = {0, 80, 39, 20, 10, 5,
                                                        3, 2,  1,  1,  1};
  return (unsigned)rate <= LSM6DS3_RATE_MAX ? periods[rate] : 0u;
}

// The full scale's sensitivity, in mg or mdps per count
static float _dev_lsm6ds3_accel_sensitivity(dev_lsm6ds3_accel_range_t range) {
  static const float mg[4] = {0.061f, 0.488f, 0.122f, 0.244f};
  return mg[(unsigned)range & 3u];
}

static float _dev_lsm6ds3_gyro_sensitivity(dev_lsm6ds3_gyro_range_t range) {
  static const float mdps[5] = {8.75f, 17.5f, 35.0f, 70.0f, 4.375f};
  return (unsigned)range < 5u ? mdps[range] : mdps[0];
}

static bool _dev_lsm6ds3_valid(const dev_lsm6ds3_config_t *config) {
  return (unsigned)config->accel_rate <= LSM6DS3_RATE_MAX &&
         (unsigned)config->gyro_rate <= LSM6DS3_RATE_MAX &&
         (unsigned)config->accel_range <= dev_lsm6ds3_accel_8g &&
         (unsigned)config->gyro_range <= dev_lsm6ds3_gyro_125dps &&
         (config->accel_rate != dev_lsm6ds3_rate_off ||
          config->gyro_rate != dev_lsm6ds3_rate_off);
}

// Reset, and then measure, with each output's two bytes from one measurement
static bool _dev_lsm6ds3_configure(dev_lsm6ds3_t *lsm6ds3) {
  if (!_dev_lsm6ds3_write(lsm6ds3, LSM6DS3_REG_CTRL3_C,
                          LSM6DS3_CTRL3_IF_INC | LSM6DS3_CTRL3_SW_RESET)) {
    return false;
  }
  uint8_t ctrl3 = LSM6DS3_CTRL3_SW_RESET;
  for (uint8_t i = 0;
       i < LSM6DS3_RESET_TRIES && (ctrl3 & LSM6DS3_CTRL3_SW_RESET) != 0; i++) {
    sys_sleep_ms(LSM6DS3_RESET_WAIT_MS);
    if (!_dev_lsm6ds3_read(lsm6ds3, LSM6DS3_REG_CTRL3_C, &ctrl3, 1u)) {
      ctrl3 = LSM6DS3_CTRL3_SW_RESET;
    }
  }
  if ((ctrl3 & LSM6DS3_CTRL3_SW_RESET) != 0) {
    return false;
  }

  const dev_lsm6ds3_config_t *config = &lsm6ds3->config;
  uint8_t ctrl1 = (uint8_t)((unsigned)config->accel_rate << 4 |
                            (unsigned)config->accel_range << 2);
  uint8_t ctrl2 = (uint8_t)((unsigned)config->gyro_rate << 4);
  if (config->gyro_range == dev_lsm6ds3_gyro_125dps) {
    ctrl2 |= LSM6DS3_CTRL2_FS_125;
  } else {
    ctrl2 |= (uint8_t)((unsigned)config->gyro_range << 2);
  }
  return _dev_lsm6ds3_write(lsm6ds3, LSM6DS3_REG_CTRL3_C,
                            LSM6DS3_CTRL3_BDU | LSM6DS3_CTRL3_IF_INC) &&
         _dev_lsm6ds3_write(lsm6ds3, LSM6DS3_REG_CTRL1_XL, ctrl1) &&
         _dev_lsm6ds3_write(lsm6ds3, LSM6DS3_REG_CTRL2_G, ctrl2);
}

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

void dev_lsm6ds3_default_config(dev_lsm6ds3_config_t *config) {
  if (config == NULL) {
    return;
  }
  *config = (dev_lsm6ds3_config_t){
      .accel_rate = dev_lsm6ds3_rate_104hz,
      .accel_range = dev_lsm6ds3_accel_2g,
      .gyro_rate = dev_lsm6ds3_rate_104hz,
      .gyro_range = dev_lsm6ds3_gyro_245dps,
  };
}

dev_lsm6ds3_t *dev_lsm6ds3_init(hw_deviceio_t *device,
                                const dev_lsm6ds3_config_t *config) {
  sys_debugf("dev", "lsm6ds3_init: device=%p config=%p", device, config);
  if (device == NULL || (config != NULL && !_dev_lsm6ds3_valid(config))) {
    return NULL;
  }
  dev_lsm6ds3_t *lsm6ds3 = sys_calloc(1, sizeof(*lsm6ds3));
  if (lsm6ds3 == NULL) {
    return NULL;
  }
  lsm6ds3->device = device;
  lsm6ds3->is_spi = hw_deviceio_bus(device) == hw_deviceio_spi;
  if (config != NULL) {
    lsm6ds3->config = *config;
  } else {
    dev_lsm6ds3_default_config(&lsm6ds3->config);
  }

  uint8_t who_am_i = 0;
  if (!_dev_lsm6ds3_read(lsm6ds3, LSM6DS3_REG_WHO_AM_I, &who_am_i, 1u) ||
      who_am_i != DEV_LSM6DS3_WHO_AM_I) {
    sys_debugf("dev", "lsm6ds3_init: who am i check failed (got 0x%02X)",
               who_am_i);
    dev_lsm6ds3_deinit(lsm6ds3);
    return NULL;
  }
  lsm6ds3->who_am_i = who_am_i;

  if (!_dev_lsm6ds3_configure(lsm6ds3)) {
    sys_debugf("dev", "lsm6ds3_init: configure failed");
    dev_lsm6ds3_deinit(lsm6ds3);
    return NULL;
  }

  // Its first readings are wrong, so they're waited out
  sys_sleep_ms(LSM6DS3_TURN_ON_MS);
  return lsm6ds3;
}

void dev_lsm6ds3_deinit(dev_lsm6ds3_t *lsm6ds3) {
  sys_debugf("dev", "lsm6ds3_deinit: lsm6ds3=%p", lsm6ds3);
  if (lsm6ds3 == NULL) {
    return;
  }
  if (lsm6ds3->who_am_i != 0) {
    _dev_lsm6ds3_write(lsm6ds3, LSM6DS3_REG_CTRL1_XL, 0u);
    _dev_lsm6ds3_write(lsm6ds3, LSM6DS3_REG_CTRL2_G, 0u);
  }
  sys_free(lsm6ds3);
}

///////////////////////////////////////////////////////////////////////////////
// PROPERTIES

uint8_t dev_lsm6ds3_who_am_i(const dev_lsm6ds3_t *lsm6ds3) {
  return lsm6ds3 != NULL ? lsm6ds3->who_am_i : 0;
}

uint32_t
dev_lsm6ds3_measurement_interval_ms(const dev_lsm6ds3_config_t *config) {
  dev_lsm6ds3_config_t defaults;
  if (config == NULL) {
    dev_lsm6ds3_default_config(&defaults);
    config = &defaults;
  }
  uint32_t accel = _dev_lsm6ds3_period_ms(config->accel_rate);
  uint32_t gyro = _dev_lsm6ds3_period_ms(config->gyro_rate);
  return accel > gyro ? accel : gyro;
}

uint32_t _dev_lsm6ds3_interval_ms(const dev_lsm6ds3_t *lsm6ds3) {
  return dev_lsm6ds3_measurement_interval_ms(&lsm6ds3->config);
}

bool _dev_lsm6ds3_has_accel(const dev_lsm6ds3_t *lsm6ds3) {
  return lsm6ds3->config.accel_rate != dev_lsm6ds3_rate_off;
}

bool _dev_lsm6ds3_has_gyro(const dev_lsm6ds3_t *lsm6ds3) {
  return lsm6ds3->config.gyro_rate != dev_lsm6ds3_rate_off;
}

///////////////////////////////////////////////////////////////////////////////
// METHODS

// New when each sensor which is on has new data, which reading clears
int _dev_lsm6ds3_fetch(dev_lsm6ds3_t *lsm6ds3, dev_lsm6ds3_data_t *data) {
  if (lsm6ds3 == NULL || data == NULL) {
    return -1;
  }
  uint8_t status = 0;
  if (!_dev_lsm6ds3_read(lsm6ds3, LSM6DS3_REG_STATUS, &status, 1u)) {
    return -1;
  }
  bool accel = _dev_lsm6ds3_has_accel(lsm6ds3);
  bool gyro = _dev_lsm6ds3_has_gyro(lsm6ds3);
  if ((accel && (status & LSM6DS3_STATUS_XLDA) == 0) ||
      (gyro && (status & LSM6DS3_STATUS_GDA) == 0)) {
    return 0;
  }
  uint8_t out[LSM6DS3_LEN_OUT];
  if (!_dev_lsm6ds3_read(lsm6ds3, LSM6DS3_REG_OUT, out, sizeof(out))) {
    return -1;
  }

  // 256 per degree, from 0 at 25 C
  data->temperature_c = 25.0f + (float)_dev_lsm6ds3_s16(&out[0]) / 256.0f;
  float dps =
      _dev_lsm6ds3_gyro_sensitivity(lsm6ds3->config.gyro_range) / 1000.0f;
  float g =
      _dev_lsm6ds3_accel_sensitivity(lsm6ds3->config.accel_range) / 1000.0f;
  for (size_t i = 0; i < 3; i++) {
    data->gyro_dps[i] =
        gyro ? (float)_dev_lsm6ds3_s16(&out[2 + 2 * i]) * dps : 0.0f;
    data->accel_g[i] =
        accel ? (float)_dev_lsm6ds3_s16(&out[8 + 2 * i]) * g : 0.0f;
  }
  return 1;
}

bool dev_lsm6ds3_read(dev_lsm6ds3_t *lsm6ds3, dev_lsm6ds3_data_t *data) {
  if (lsm6ds3 == NULL || data == NULL) {
    return false;
  }
  uint32_t max_wait_ms = 2 * _dev_lsm6ds3_interval_ms(lsm6ds3);
  for (uint32_t waited_ms = 0;; waited_ms += LSM6DS3_POLL_MS) {
    int fetched = _dev_lsm6ds3_fetch(lsm6ds3, data);
    if (fetched != 0) {
      return fetched > 0;
    }
    if (waited_ms >= max_wait_ms) {
      return false;
    }
    sys_sleep_ms(LSM6DS3_POLL_MS);
  }
}

#include "../io.h"
#include "private.h"
#include <picofuse/dev/bme280.h>
#include <picofuse/hw.h>
#include <picofuse/sys.h>
#include <stddef.h>
#include <stdint.h>

// Registers, from the datasheet's memory map (section 5.3)
#define BME280_REG_CALIB_TP 0x88u // dig_T1 to dig_P9, then dig_H1 at 0xA1
#define BME280_REG_CHIP_ID 0xD0u
#define BME280_REG_RESET 0xE0u
#define BME280_REG_CALIB_H 0xE1u // dig_H2 to dig_H6
#define BME280_REG_CTRL_HUM 0xF2u
#define BME280_REG_STATUS 0xF3u // then ctrl_meas, config and the data at 0xF7
#define BME280_REG_CTRL_MEAS 0xF4u
#define BME280_REG_CONFIG 0xF5u

#define BME280_LEN_CALIB_TP 26u
#define BME280_LEN_CALIB_H 7u
#define BME280_LEN_STATUS_DATA 12u // 0xF3 to 0xFE
#define BME280_DATA_OFFSET 4u      // of 0xF7 in a read from 0xF3

#define BME280_RESET_CMD 0xB6u
#define BME280_STATUS_MEASURING 0x08u
#define BME280_STATUS_IM_UPDATE 0x01u
#define BME280_MODE_MSK 0x03u
#define BME280_MODE_FORCED 0x01u

#define BME280_OS_MAX 5u
#define BME280_FILTER_MAX 4u

#define BME280_RESET_WAIT_MS 2u // start-up time, after a reset
#define BME280_RESET_TRIES 10u  // waits for the calibration to be copied
#define BME280_MEAS_POLL_MS 2u  // between looks at a measurement
#define BME280_MEAS_MARGIN_MS 20u

///////////////////////////////////////////////////////////////////////////////
// TYPES

typedef struct {
  uint16_t t1;
  int16_t t2, t3;
  uint16_t p1;
  int16_t p2, p3, p4, p5, p6, p7, p8, p9;
  uint8_t h1, h3;
  int16_t h2, h4, h5;
  int8_t h6;
} _dev_bme280_calib_t;

// device is not owned - see dev_bme280_init()'s header doc
struct dev_bme280_t {
  hw_deviceio_t *device;
  bool is_spi;
  uint8_t chip_id;
  dev_bme280_config_t config;
  _dev_bme280_calib_t calib;
};

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS - REGISTER I/O

// On SPI, an address's top bit is 1 for a read and 0 for a write, which I2C
// doesn't have, and hw_deviceio_read_reg()/write_reg() send as it is
static bool _dev_bme280_write(dev_bme280_t *bme280, uint8_t reg,
                              uint8_t value) {
  uint8_t addr = bme280->is_spi ? (reg & 0x7Fu) : reg;
  return hw_deviceio_write_reg(bme280->device, addr, &value, 1u,
                               DEV_IO_TIMEOUT_MS) == 1u;
}

static bool _dev_bme280_read(dev_bme280_t *bme280, uint8_t reg, uint8_t *data,
                             size_t len) {
  uint8_t addr = bme280->is_spi ? (reg | 0x80u) : reg;
  return hw_deviceio_read_reg(bme280->device, addr, data, len,
                              DEV_IO_TIMEOUT_MS) == len;
}

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS - CONFIGURATION

static uint16_t _dev_bme280_u16(const uint8_t *data) {
  return (uint16_t)(((uint16_t)data[1] << 8) | data[0]);
}

// Out-of-range oversampling's 1x, and temperature's never skipped
static uint8_t _dev_bme280_os(uint8_t os) {
  return os > BME280_OS_MAX ? 1u : os;
}

static uint8_t _dev_bme280_os_temp(const dev_bme280_config_t *config) {
  uint8_t os = _dev_bme280_os(config->os_temp);
  return os == 0 ? 1u : os;
}

// The datasheet's maximum (section 9.1): 1.25 ms, and 2.3 ms for each
// oversample, and 0.575 ms for pressure and humidity, if they're measured
static uint32_t
_dev_bme280_measurement_duration_ms(const dev_bme280_config_t *config,
                                    bool humidity) {
  static const uint8_t samples[BME280_OS_MAX + 1] = {0, 1, 2, 4, 8, 16};
  uint8_t os_press = _dev_bme280_os(config->os_press);
  uint8_t os_hum = humidity ? _dev_bme280_os(config->os_hum) : 0;

  uint32_t us = 1250u + 2300u * samples[_dev_bme280_os_temp(config)];
  if (os_press != 0) {
    us += 2300u * samples[os_press] + 575u;
  }
  if (os_hum != 0) {
    us += 2300u * samples[os_hum] + 575u;
  }
  return (us + 999u) / 1000u;
}

// The calibration's read once the reset's copied it from the NVM
static bool _dev_bme280_read_calib(dev_bme280_t *bme280) {
  uint8_t status = BME280_STATUS_IM_UPDATE;
  for (uint8_t i = 0;
       i < BME280_RESET_TRIES && (status & BME280_STATUS_IM_UPDATE) != 0; i++) {
    sys_sleep_ms(BME280_RESET_WAIT_MS);
    if (!_dev_bme280_read(bme280, BME280_REG_STATUS, &status, 1u)) {
      status = BME280_STATUS_IM_UPDATE;
    }
  }
  if ((status & BME280_STATUS_IM_UPDATE) != 0) {
    return false;
  }

  uint8_t tp[BME280_LEN_CALIB_TP];
  if (!_dev_bme280_read(bme280, BME280_REG_CALIB_TP, tp, sizeof(tp))) {
    return false;
  }
  _dev_bme280_calib_t *calib = &bme280->calib;
  calib->t1 = _dev_bme280_u16(&tp[0]);
  calib->t2 = (int16_t)_dev_bme280_u16(&tp[2]);
  calib->t3 = (int16_t)_dev_bme280_u16(&tp[4]);
  calib->p1 = _dev_bme280_u16(&tp[6]);
  int16_t *p[] = {&calib->p2, &calib->p3, &calib->p4, &calib->p5,
                  &calib->p6, &calib->p7, &calib->p8, &calib->p9};
  for (size_t i = 0; i < sizeof(p) / sizeof(p[0]); i++) {
    *p[i] = (int16_t)_dev_bme280_u16(&tp[8 + 2 * i]);
  }
  calib->h1 = tp[25];
  if (bme280->chip_id != DEV_BME280_CHIP_ID) {
    return true;
  }

  // dig_H4 and dig_H5 are 12 bits, signed, sharing 0xE5
  uint8_t h[BME280_LEN_CALIB_H];
  if (!_dev_bme280_read(bme280, BME280_REG_CALIB_H, h, sizeof(h))) {
    return false;
  }
  calib->h2 = (int16_t)_dev_bme280_u16(&h[0]);
  calib->h3 = h[2];
  calib->h4 = (int16_t)(((int16_t)(int8_t)h[3] * 16) | (h[4] & 0x0F));
  calib->h5 = (int16_t)(((int16_t)(int8_t)h[5] * 16) | (h[4] >> 4));
  calib->h6 = (int8_t)h[6];
  return true;
}

// Humidity's oversampling takes effect with the next write of ctrl_meas, which
// starts each measurement, and the filter's set while it sleeps
static bool _dev_bme280_configure(dev_bme280_t *bme280) {
  uint8_t filter = bme280->config.iir_filter > BME280_FILTER_MAX
                       ? 0u
                       : bme280->config.iir_filter;
  if (!_dev_bme280_write(bme280, BME280_REG_CONFIG, (uint8_t)(filter << 2))) {
    return false;
  }
  if (bme280->chip_id == DEV_BME280_CHIP_ID &&
      !_dev_bme280_write(bme280, BME280_REG_CTRL_HUM,
                         _dev_bme280_os(bme280->config.os_hum))) {
    return false;
  }
  return true;
}

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS - COMPENSATION

// The datasheet's integer formulas (section 4.2.3): temperature in 0.01 C,
// which sets t_fine for the others
static int32_t _dev_bme280_temperature(const _dev_bme280_calib_t *c,
                                       int32_t adc, int32_t *t_fine) {
  int32_t var1 = (((adc >> 3) - ((int32_t)c->t1 << 1)) * (int32_t)c->t2) >> 11;
  int32_t var2 = (adc >> 4) - (int32_t)c->t1;
  var2 = (((var2 * var2) >> 12) * (int32_t)c->t3) >> 14;
  *t_fine = var1 + var2;
  return (*t_fine * 5 + 128) >> 8;
}

// Pressure in Pa, Q24.8
static uint32_t _dev_bme280_pressure(const _dev_bme280_calib_t *c, int32_t adc,
                                     int32_t t_fine) {
  int64_t var1 = (int64_t)t_fine - 128000;
  int64_t var2 = var1 * var1 * (int64_t)c->p6;
  var2 += (var1 * (int64_t)c->p5) * 131072;
  var2 += (int64_t)c->p4 * 34359738368;
  var1 =
      ((var1 * var1 * (int64_t)c->p3) >> 8) + ((var1 * (int64_t)c->p2) * 4096);
  var1 = ((((int64_t)1 << 47) + var1) * (int64_t)c->p1) >> 33;
  if (var1 == 0) {
    return 0;
  }
  int64_t p = 1048576 - adc;
  p = ((p * 2147483648) - var2) * 3125 / var1;
  var1 = ((int64_t)c->p9 * (p >> 13) * (p >> 13)) >> 25;
  var2 = ((int64_t)c->p8 * p) >> 19;
  p = ((p + var1 + var2) >> 8) + ((int64_t)c->p7 * 16);
  return (uint32_t)p;
}

// Relative humidity in %, Q22.10
static uint32_t _dev_bme280_humidity(const _dev_bme280_calib_t *c, int32_t adc,
                                     int32_t t_fine) {
  int32_t v = t_fine - 76800;
  v = (((adc * 16384) - ((int32_t)c->h4 * 1048576) - ((int32_t)c->h5 * v) +
        16384) >>
       15) *
      (((((((v * (int32_t)c->h6) >> 10) *
           (((v * (int32_t)c->h3) >> 11) + 32768)) >>
          10) +
         2097152) *
            (int32_t)c->h2 +
        8192) >>
       14);
  v -= ((((v >> 15) * (v >> 15)) >> 7) * (int32_t)c->h1) >> 4;
  v = v < 0 ? 0 : v;
  v = v > 419430400 ? 419430400 : v;
  return (uint32_t)(v >> 12);
}

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

void dev_bme280_default_config(dev_bme280_config_t *config) {
  if (config == NULL) {
    return;
  }
  *config = (dev_bme280_config_t){
      .os_temp = dev_bme280_oversampling_1x,
      .os_press = dev_bme280_oversampling_1x,
      .os_hum = dev_bme280_oversampling_1x,
      .iir_filter = dev_bme280_iir_filter_off,
  };
}

dev_bme280_t *dev_bme280_init(hw_deviceio_t *device,
                              const dev_bme280_config_t *config) {
  sys_debugf("dev", "bme280_init: device=%p config=%p", device, config);
  if (device == NULL) {
    return NULL;
  }
  dev_bme280_t *bme280 = sys_calloc(1, sizeof(*bme280));
  if (bme280 == NULL) {
    return NULL;
  }
  bme280->device = device;
  bme280->is_spi = hw_deviceio_bus(device) == hw_deviceio_spi;
  if (config != NULL) {
    bme280->config = *config;
  } else {
    dev_bme280_default_config(&bme280->config);
  }

  uint8_t chip_id = 0;
  if (!_dev_bme280_read(bme280, BME280_REG_CHIP_ID, &chip_id, 1u) ||
      (chip_id != DEV_BME280_CHIP_ID && chip_id != DEV_BMP280_CHIP_ID)) {
    sys_debugf("dev", "bme280_init: chip id check failed (got 0x%02X)",
               chip_id);
    dev_bme280_deinit(bme280);
    return NULL;
  }
  bme280->chip_id = chip_id;

  if (!_dev_bme280_write(bme280, BME280_REG_RESET, BME280_RESET_CMD) ||
      !_dev_bme280_read_calib(bme280) || !_dev_bme280_configure(bme280)) {
    sys_debugf("dev", "bme280_init: reset or configure failed");
    dev_bme280_deinit(bme280);
    return NULL;
  }
  return bme280;
}

void dev_bme280_deinit(dev_bme280_t *bme280) {
  sys_debugf("dev", "bme280_deinit: bme280=%p", bme280);
  sys_free(bme280);
}

///////////////////////////////////////////////////////////////////////////////
// PROPERTIES

uint8_t dev_bme280_chip_id(const dev_bme280_t *bme280) {
  return bme280 != NULL ? bme280->chip_id : 0;
}

uint32_t dev_bme280_measurement_duration_ms(const dev_bme280_config_t *config) {
  dev_bme280_config_t defaults;
  if (config == NULL) {
    dev_bme280_default_config(&defaults);
    config = &defaults;
  }
  return _dev_bme280_measurement_duration_ms(config, true);
}

bool _dev_bme280_has_pressure(const dev_bme280_t *bme280) {
  return _dev_bme280_os(bme280->config.os_press) != 0;
}

bool _dev_bme280_has_humidity(const dev_bme280_t *bme280) {
  return bme280->chip_id == DEV_BME280_CHIP_ID &&
         _dev_bme280_os(bme280->config.os_hum) != 0;
}

///////////////////////////////////////////////////////////////////////////////
// METHODS

bool _dev_bme280_start(dev_bme280_t *bme280) {
  if (bme280 == NULL) {
    return false;
  }
  uint8_t ctrl_meas = (uint8_t)((_dev_bme280_os_temp(&bme280->config) << 5) |
                                (_dev_bme280_os(bme280->config.os_press) << 2) |
                                BME280_MODE_FORCED);
  return _dev_bme280_write(bme280, BME280_REG_CTRL_MEAS, ctrl_meas);
}

uint32_t _dev_bme280_duration_ms(const dev_bme280_t *bme280) {
  return _dev_bme280_measurement_duration_ms(
      &bme280->config, bme280->chip_id == DEV_BME280_CHIP_ID);
}

// It's done when it's back asleep, which a forced measurement is once it's
// over, and it's not measuring. The status and the data are read at once.
int _dev_bme280_fetch(dev_bme280_t *bme280, dev_bme280_data_t *data) {
  if (bme280 == NULL || data == NULL) {
    return -1;
  }
  uint8_t field[BME280_LEN_STATUS_DATA];
  if (!_dev_bme280_read(bme280, BME280_REG_STATUS, field, sizeof(field))) {
    return -1;
  }
  if ((field[0] & BME280_STATUS_MEASURING) != 0 ||
      (field[1] & BME280_MODE_MSK) != 0) {
    return 0;
  }

  const uint8_t *d = &field[BME280_DATA_OFFSET];
  int32_t adc_p =
      (int32_t)(((uint32_t)d[0] << 12) | ((uint32_t)d[1] << 4) | (d[2] >> 4));
  int32_t adc_t =
      (int32_t)(((uint32_t)d[3] << 12) | ((uint32_t)d[4] << 4) | (d[5] >> 4));
  int32_t adc_h = (int32_t)(((uint32_t)d[6] << 8) | d[7]);

  int32_t t_fine = 0;
  int32_t temp_x100 = _dev_bme280_temperature(&bme280->calib, adc_t, &t_fine);
  data->temperature_c = (float)temp_x100 / 100.0f;
  data->pressure_pa =
      _dev_bme280_has_pressure(bme280)
          ? (float)_dev_bme280_pressure(&bme280->calib, adc_p, t_fine) / 256.0f
          : 0.0f;
  data->humidity_pct =
      _dev_bme280_has_humidity(bme280)
          ? (float)_dev_bme280_humidity(&bme280->calib, adc_h, t_fine) / 1024.0f
          : 0.0f;
  return 1;
}

bool dev_bme280_read(dev_bme280_t *bme280, dev_bme280_data_t *data) {
  if (bme280 == NULL || data == NULL || !_dev_bme280_start(bme280)) {
    return false;
  }
  uint32_t max_wait_ms =
      _dev_bme280_duration_ms(bme280) + BME280_MEAS_MARGIN_MS;
  for (uint32_t waited_ms = 0; waited_ms < max_wait_ms;
       waited_ms += BME280_MEAS_POLL_MS) {
    sys_sleep_ms(BME280_MEAS_POLL_MS);
    int fetched = _dev_bme280_fetch(bme280, data);
    if (fetched != 0) {
      return fetched > 0;
    }
  }
  return false;
}

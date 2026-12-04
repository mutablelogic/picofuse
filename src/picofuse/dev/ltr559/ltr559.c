#include "../io.h"
#include "private.h"
#include <picofuse/dev/ltr559.h>
#include <picofuse/hw.h>
#include <picofuse/sys.h>
#include <stddef.h>
#include <stdint.h>

// Registers, from the datasheet's register set (section 10)
#define LTR559_REG_ALS_CONTR 0x80u
#define LTR559_REG_PS_CONTR 0x81u
#define LTR559_REG_ALS_MEAS_RATE 0x85u
#define LTR559_REG_PART_ID 0x86u
#define LTR559_REG_MANUFAC_ID 0x87u
#define LTR559_REG_ALS_DATA 0x88u // CH1, then CH0, then the status
#define LTR559_REG_STATUS 0x8Cu   // then PS_DATA

#define LTR559_MANUFAC_ID 0x05u
#define LTR559_PART_MSK 0xF0u

#define LTR559_ALS_ACTIVE 0x01u
#define LTR559_ALS_RESET 0x02u
#define LTR559_ALS_GAIN_POS 2u
#define LTR559_PS_ACTIVE 0x02u
#define LTR559_ALS_INT_POS 3u

#define LTR559_STATUS_ALS_INVALID 0x80u
#define LTR559_STATUS_ALS_NEW 0x04u
#define LTR559_PS_DATA_MSK 0x07FFu

#define LTR559_RESET_WAIT_MS 5u
#define LTR559_RESET_TRIES 10u
#define LTR559_POLL_MS 5u
#define LTR559_WAKEUP_MS 10u // from standby, at most

///////////////////////////////////////////////////////////////////////////////
// TYPES

// device is not owned - see dev_ltr559_init()'s header doc
struct dev_ltr559_t {
  hw_deviceio_t *device;
  uint8_t part_id;
  dev_ltr559_config_t config;
};

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

static bool _dev_ltr559_write(dev_ltr559_t *ltr559, uint8_t reg,
                              uint8_t value) {
  return hw_deviceio_write_reg(ltr559->device, reg, &value, 1u,
                               DEV_IO_TIMEOUT_MS) == 1u;
}

static bool _dev_ltr559_read(dev_ltr559_t *ltr559, uint8_t reg, uint8_t *data,
                             size_t len) {
  return hw_deviceio_read_reg(ltr559->device, reg, data, len,
                              DEV_IO_TIMEOUT_MS) == len;
}

// The gain's multiplier, or 0 for one which is reserved
static uint8_t _dev_ltr559_gain(dev_ltr559_gain_t gain) {
  static const uint8_t gains[8] = {1, 2, 4, 8, 0, 0, 48, 96};
  return (unsigned)gain < 8u ? gains[gain] : 0u;
}

static uint16_t _dev_ltr559_integration_ms(dev_ltr559_integration_t time) {
  static const uint16_t times[8] = {100, 50, 200, 400, 150, 250, 300, 350};
  return times[(unsigned)time & 7u];
}

// The measurement rate, as its register field, which is the first at least as
// long as the integration, as the sensor would otherwise make it
static uint8_t _dev_ltr559_rate(const dev_ltr559_config_t *config,
                                uint16_t *rate_ms) {
  static const uint16_t rates[] = {50, 100, 200, 500};
  uint16_t time = _dev_ltr559_integration_ms(config->integration);
  uint8_t rate = 0;
  while (rates[rate] < time) {
    rate++;
  }
  *rate_ms = rates[rate];
  return rate;
}

// Lite-On's formula, by the ratio of infrared to all of the light, for the
// coefficients in 1/10000s, scaled by the gain and the integration time in
// 100 ms
static float _dev_ltr559_lux(const dev_ltr559_config_t *config, uint16_t ch0,
                             uint16_t ch1) {
  uint32_t total = (uint32_t)ch0 + ch1;
  if (total == 0) {
    return 0.0f;
  }
  uint32_t ratio = (uint32_t)ch1 * 1000u / total;
  float lux;
  if (ratio < 450u) {
    lux = 1.7743f * ch0 + 1.1059f * ch1;
  } else if (ratio < 640u) {
    lux = 4.2785f * ch0 - 1.9548f * ch1;
  } else if (ratio < 850u) {
    lux = 0.5926f * ch0 + 0.1185f * ch1;
  } else {
    return 0.0f;
  }
  float scale = (float)_dev_ltr559_gain(config->gain) *
                (float)_dev_ltr559_integration_ms(config->integration) / 100.0f;
  return lux > 0.0f ? lux / scale : 0.0f;
}

// Reset, and then measure
static bool _dev_ltr559_configure(dev_ltr559_t *ltr559) {
  if (!_dev_ltr559_write(ltr559, LTR559_REG_ALS_CONTR, LTR559_ALS_RESET)) {
    return false;
  }
  uint8_t contr = LTR559_ALS_RESET;
  for (uint8_t i = 0; i < LTR559_RESET_TRIES && (contr & LTR559_ALS_RESET);
       i++) {
    sys_sleep_ms(LTR559_RESET_WAIT_MS);
    if (!_dev_ltr559_read(ltr559, LTR559_REG_ALS_CONTR, &contr, 1u)) {
      contr = LTR559_ALS_RESET;
    }
  }
  if ((contr & LTR559_ALS_RESET) != 0) {
    return false;
  }

  uint16_t rate_ms;
  uint8_t rate = _dev_ltr559_rate(&ltr559->config, &rate_ms);
  uint8_t meas_rate = (uint8_t)(((unsigned)ltr559->config.integration & 7u)
                                    << LTR559_ALS_INT_POS |
                                rate);
  uint8_t als = (uint8_t)((unsigned)ltr559->config.gain << LTR559_ALS_GAIN_POS |
                          LTR559_ALS_ACTIVE);
  uint8_t ps = ltr559->config.proximity ? LTR559_PS_ACTIVE : 0u;
  return _dev_ltr559_write(ltr559, LTR559_REG_ALS_MEAS_RATE, meas_rate) &&
         _dev_ltr559_write(ltr559, LTR559_REG_PS_CONTR, ps) &&
         _dev_ltr559_write(ltr559, LTR559_REG_ALS_CONTR, als);
}

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

void dev_ltr559_default_config(dev_ltr559_config_t *config) {
  if (config == NULL) {
    return;
  }
  *config = (dev_ltr559_config_t){
      .gain = dev_ltr559_gain_4x,
      .integration = dev_ltr559_integration_100ms,
      .proximity = true,
  };
}

dev_ltr559_t *dev_ltr559_init(hw_deviceio_t *device,
                              const dev_ltr559_config_t *config) {
  sys_debugf("dev", "ltr559_init: device=%p config=%p", device, config);
  if (device == NULL ||
      (config != NULL && _dev_ltr559_gain(config->gain) == 0)) {
    return NULL;
  }
  dev_ltr559_t *ltr559 = sys_calloc(1, sizeof(*ltr559));
  if (ltr559 == NULL) {
    return NULL;
  }
  ltr559->device = device;
  if (config != NULL) {
    ltr559->config = *config;
  } else {
    dev_ltr559_default_config(&ltr559->config);
  }

  uint8_t ids[2] = {0};
  if (!_dev_ltr559_read(ltr559, LTR559_REG_PART_ID, ids, sizeof(ids)) ||
      (ids[0] & LTR559_PART_MSK) != DEV_LTR559_PART_ID ||
      ids[1] != LTR559_MANUFAC_ID) {
    sys_debugf("dev", "ltr559_init: id check failed (got 0x%02X 0x%02X)",
               ids[0], ids[1]);
    dev_ltr559_deinit(ltr559);
    return NULL;
  }
  ltr559->part_id = ids[0];

  if (!_dev_ltr559_configure(ltr559)) {
    sys_debugf("dev", "ltr559_init: configure failed");
    dev_ltr559_deinit(ltr559);
    return NULL;
  }
  return ltr559;
}

void dev_ltr559_deinit(dev_ltr559_t *ltr559) {
  sys_debugf("dev", "ltr559_deinit: ltr559=%p", ltr559);
  if (ltr559 == NULL) {
    return;
  }
  if (ltr559->part_id != 0) {
    _dev_ltr559_write(ltr559, LTR559_REG_PS_CONTR, 0u);
    _dev_ltr559_write(ltr559, LTR559_REG_ALS_CONTR, 0u);
  }
  sys_free(ltr559);
}

///////////////////////////////////////////////////////////////////////////////
// PROPERTIES

uint8_t dev_ltr559_part_id(const dev_ltr559_t *ltr559) {
  return ltr559 != NULL ? ltr559->part_id : 0;
}

uint32_t dev_ltr559_measurement_interval_ms(const dev_ltr559_config_t *config) {
  dev_ltr559_config_t defaults;
  if (config == NULL) {
    dev_ltr559_default_config(&defaults);
    config = &defaults;
  }
  uint16_t rate_ms;
  _dev_ltr559_rate(config, &rate_ms);
  return rate_ms;
}

uint32_t _dev_ltr559_interval_ms(const dev_ltr559_t *ltr559) {
  return dev_ltr559_measurement_interval_ms(&ltr559->config);
}

bool _dev_ltr559_has_proximity(const dev_ltr559_t *ltr559) {
  return ltr559->config.proximity;
}

///////////////////////////////////////////////////////////////////////////////
// METHODS

// The status is read first, as reading the data clears it, and then the data,
// channel 1 first, as the datasheet says, which holds it until channel 0's read
int _dev_ltr559_fetch(dev_ltr559_t *ltr559, dev_ltr559_data_t *data) {
  if (ltr559 == NULL || data == NULL) {
    return -1;
  }
  uint8_t status = 0;
  if (!_dev_ltr559_read(ltr559, LTR559_REG_STATUS, &status, 1u)) {
    return -1;
  }
  if ((status & LTR559_STATUS_ALS_NEW) == 0 ||
      (status & LTR559_STATUS_ALS_INVALID) != 0) {
    return 0;
  }
  uint8_t field[7];
  if (!_dev_ltr559_read(ltr559, LTR559_REG_ALS_DATA, field, sizeof(field))) {
    return -1;
  }
  data->ch1 = (uint16_t)(field[0] | (uint16_t)field[1] << 8);
  data->ch0 = (uint16_t)(field[2] | (uint16_t)field[3] << 8);
  data->proximity = ltr559->config.proximity
                        ? (uint16_t)((field[5] | (uint16_t)field[6] << 8) &
                                     LTR559_PS_DATA_MSK)
                        : 0u;
  data->lux = _dev_ltr559_lux(&ltr559->config, data->ch0, data->ch1);
  return 1;
}

bool dev_ltr559_read(dev_ltr559_t *ltr559, dev_ltr559_data_t *data) {
  if (ltr559 == NULL || data == NULL) {
    return false;
  }
  uint32_t max_wait_ms =
      _dev_ltr559_interval_ms(ltr559) +
      _dev_ltr559_integration_ms(ltr559->config.integration) + LTR559_WAKEUP_MS;
  for (uint32_t waited_ms = 0;; waited_ms += LTR559_POLL_MS) {
    int fetched = _dev_ltr559_fetch(ltr559, data);
    if (fetched != 0) {
      return fetched > 0;
    }
    if (waited_ms >= max_wait_ms) {
      return false;
    }
    sys_sleep_ms(LTR559_POLL_MS);
  }
}

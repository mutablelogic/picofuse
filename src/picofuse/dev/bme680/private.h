#pragma once
#include <picofuse/dev/bme680.h>
#include <stdint.h>

// A measurement in two halves, for a caller which can't block for it, such
// as HID (see hid.c): _dev_bme680_start() starts one in forced mode, which
// takes _dev_bme680_duration_ms(), and _dev_bme680_fetch() reads it once
// it's done, returning 1 with data, 0 if it isn't done yet, or -1 on an
// error. dev_bme680_read() is the two, waiting in between.
bool _dev_bme680_start(dev_bme680_t *bme680);
uint32_t _dev_bme680_duration_ms(const dev_bme680_t *bme680);
int _dev_bme680_fetch(dev_bme680_t *bme680, dev_bme680_data_t *data);

#define BME680_LEN_COEFF1 23u
#define BME680_LEN_COEFF2 14u
#define BME680_LEN_COEFF3 5u
#define BME680_LEN_COEFF_ALL 42u
#define BME680_LEN_FIELD 17u

#define BME680_FIELD_NEW_DATA_MSK 0x80u
#define BME680_FIELD_GAS_RANGE_MSK 0x0Fu
#define BME680_FIELD_GASM_VALID_MSK 0x20u
#define BME680_FIELD_HEAT_STAB_MSK 0x10u

#define BME680_BIT_H1_DATA_MSK 0x0Fu

#define BME680_RHRANGE_MSK 0x30u
#define BME680_RSERROR_MSK 0xF0u

#define BME680_HCTRL_MSK 0x08u
#define BME680_HCTRL_POS 3u

#define BME680_NBCONV_MSK 0x0Fu

#define BME680_RUN_GAS_MSK 0x30u
#define BME680_RUN_GAS_POS 4u

#define BME680_OSH_MSK 0x07u

#define BME680_OST_MSK 0xE0u
#define BME680_OST_POS 5u

#define BME680_OSP_MSK 0x1Cu
#define BME680_OSP_POS 2u

#define BME680_FILTER_MSK 0x1Cu
#define BME680_FILTER_POS 2u

#define BME680_MODE_MSK 0x03u
#define BME680_FORCED_MODE 0x01u

#define BME680_ENABLE_HEATER 0x00u
#define BME680_ENABLE_GAS_MEAS_LOW 0x01u
#define BME680_ENABLE_GAS_MEAS_HIGH 0x02u

#define BME680_OS_MAX 5u
#define BME680_FILTER_MAX 7u

#define BME680_MEAS_POLL_MS 5u
#define BME680_MEAS_POLL_MARGIN_MS 50u

#define BME680_IO_RETRY_COUNT 3u
#define BME680_IO_RETRY_DELAY_MS 2u

#define BME680_CONCAT_BYTES(msb, lsb) (((uint16_t)(msb) << 8) | (uint16_t)(lsb))

#define BME680_SET_BITS(reg_data, msk, pos, data)                              \
  (((reg_data) & ~(msk)) | ((((data) << (pos)) & (msk))))

#define BME680_SET_BITS_POS_0(reg_data, msk, data)                             \
  (((reg_data) & ~(msk)) | ((data) & (msk)))

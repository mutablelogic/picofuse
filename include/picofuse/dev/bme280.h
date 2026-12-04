/**
 * @file bme280.h
 * @brief Bosch BME280 and BMP280 environmental sensor interface.
 * @defgroup BME280 BME280
 * @ingroup Sensor
 *
 * The BME280 measures temperature, pressure and humidity, and the BMP280,
 * which is the same but for humidity, temperature and pressure, over I2C or
 * SPI. Each measurement is made on request, in forced mode, so the sensor
 * sleeps in between.
 */
#pragma once

#include <picofuse/hid/event.h>
#include <picofuse/hw.h>
#include <stdbool.h>
#include <stdint.h>

///////////////////////////////////////////////////////////////////////////////
// CONSTANTS

/**
 * @def DEV_BME280_I2C_ADDR_PRIMARY
 * @ingroup BME280
 * @brief 7-bit I2C address when the SDO pin is tied low, as on Pimoroni's
 * breakouts.
 */
#define DEV_BME280_I2C_ADDR_PRIMARY 0x76

/**
 * @def DEV_BME280_I2C_ADDR_SECONDARY
 * @ingroup BME280
 * @brief 7-bit I2C address when the SDO pin is tied high.
 */
#define DEV_BME280_I2C_ADDR_SECONDARY 0x77

/**
 * @def DEV_BME280_CHIP_ID
 * @ingroup BME280
 * @brief A BME280's chip ID (see dev_bme280_chip_id()).
 */
#define DEV_BME280_CHIP_ID 0x60

/**
 * @def DEV_BMP280_CHIP_ID
 * @ingroup BME280
 * @brief A BMP280's chip ID, which has no humidity (see dev_bme280_chip_id()).
 */
#define DEV_BMP280_CHIP_ID 0x58

///////////////////////////////////////////////////////////////////////////////
// TYPES

/**
 * @brief Opaque BME280 handle.
 * @ingroup BME280
 */
typedef struct dev_bme280_t dev_bme280_t;

/**
 * @brief Oversampling of a measurement, or skip to leave it out. Temperature
 * can't be left out, as the others are compensated with it, so it's 1x for
 * skip.
 * @ingroup BME280
 */
typedef enum {
  dev_bme280_oversampling_skip = 0,
  dev_bme280_oversampling_1x = 1,
  dev_bme280_oversampling_2x = 2,
  dev_bme280_oversampling_4x = 3,
  dev_bme280_oversampling_8x = 4,
  dev_bme280_oversampling_16x = 5,
} dev_bme280_oversampling_t;

/**
 * @brief IIR filter coefficient applied to temperature and pressure.
 * @ingroup BME280
 */
typedef enum {
  dev_bme280_iir_filter_off = 0,
  dev_bme280_iir_filter_2 = 1,
  dev_bme280_iir_filter_4 = 2,
  dev_bme280_iir_filter_8 = 3,
  dev_bme280_iir_filter_16 = 4,
} dev_bme280_iir_filter_t;

/**
 * @brief BME280 measurement values.
 * @ingroup BME280
 */
typedef struct {
  float temperature_c; ///< Temperature in degrees Celsius.
  float pressure_pa;   ///< Pressure in pascals, or 0 if it's skipped.
  float humidity_pct;  ///< Relative humidity in percent, or 0 if it's skipped
                       ///< or the sensor's a BMP280.
} dev_bme280_data_t;

/**
 * @brief BME280 configuration.
 * @ingroup BME280
 */
typedef struct {
  dev_bme280_oversampling_t os_temp;  ///< Temperature oversampling.
  dev_bme280_oversampling_t os_press; ///< Pressure oversampling.
  dev_bme280_oversampling_t
      os_hum; ///< Humidity oversampling, unused on a BMP280.
  dev_bme280_iir_filter_t iir_filter; ///< IIR filter coefficient.
} dev_bme280_config_t;

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

/** @name Lifecycle
 * @{ */

/**
 * @brief Fill a config with the defaults, Bosch's for weather monitoring: 1x
 * oversampling of each, and no filter.
 * @ingroup BME280
 * @param config Config to fill.
 */
void dev_bme280_default_config(dev_bme280_config_t *config);

/**
 * @brief Initialize a BME280 or BMP280.
 * @ingroup BME280
 * @param device Device I/O handle to communicate over, from hw_i2c_init*()
 * or hw_spi_init*() (see hw/i2c.h, hw/spi.h).
 * @param config Optional configuration. Pass NULL for defaults.
 * @return Handle, or NULL if it isn't a BME280 or BMP280, or it fails. Release
 * it with dev_bme280_deinit().
 */
dev_bme280_t *dev_bme280_init(hw_deviceio_t *device,
                              const dev_bme280_config_t *config);

/**
 * @brief Deinitialize a BME280.
 * @ingroup BME280
 * @param bme280 Handle, or NULL.
 * The hw_deviceio_t it was initialized with is left open, since
 * dev_bme280_init() doesn't take ownership of it.
 */
void dev_bme280_deinit(dev_bme280_t *bme280);

/** @} */

///////////////////////////////////////////////////////////////////////////////
// PROPERTIES

/** @name Properties
 * @{ */

/**
 * @brief Get the chip ID, which is DEV_BME280_CHIP_ID or DEV_BMP280_CHIP_ID.
 * @ingroup BME280
 * @param bme280 Handle.
 * @return Chip ID, or 0 when the handle is NULL.
 */
uint8_t dev_bme280_chip_id(const dev_bme280_t *bme280);

/**
 * @brief Calculate how long a measurement takes, at most, for a configuration.
 * @ingroup BME280
 * @param config Configuration, or NULL for defaults.
 * @return Duration in milliseconds, which is 10 for the defaults.
 */
uint32_t dev_bme280_measurement_duration_ms(const dev_bme280_config_t *config);

/** @} */

///////////////////////////////////////////////////////////////////////////////
// METHODS

/** @name Methods
 * @{ */

/**
 * @brief Make a measurement, waiting for it.
 * @ingroup BME280
 * @param bme280 Handle.
 * @param data Structure to receive the values.
 * @retval true Read succeeded.
 * @retval false Read failed.
 */
bool dev_bme280_read(dev_bme280_t *bme280, dev_bme280_data_t *data);

/**
 * @brief Register a BME280 as a HID sensor, which samples it on an interval
 * and publishes its readings as metric events.
 * @ingroup BME280
 * @param instance HID instance that owns the registration.
 * @param bme280 Handle, from dev_bme280_init().
 * @param interval_ms Time between the starts of samples, in milliseconds.
 * 0 is 5000 ms. It's at least a measurement's duration and a margin.
 * @param userdata Opaque user data retrievable via hid_device_userdata() on
 * the returned device. To reach @p bme280 itself instead, use
 * hid_device_handle().
 * @return Registered HID device, named `"bme280"`, or `"bmp280"` for a BMP280,
 * of class hid_class_sensor, or `NULL` on failure.
 * Each sample publishes hid_event_type_metric events: `"temp"` (`"C"`),
 * `"pressure"` (`"Pa"`) and, on a BME280, `"humidity"` (`"%"`), leaving out
 * those which are skipped. Every sample is published, changed or not.
 * A poll never waits for the sensor. Don't call dev_bme280_read() on
 * @p bme280 while it's registered. hid_deregister() leaves @p bme280
 * initialized: release it with dev_bme280_deinit() afterwards.
 */
hid_device_t *dev_bme280_register_hid(hid_t *instance, dev_bme280_t *bme280,
                                      uint32_t interval_ms, void *userdata);

/** @} */

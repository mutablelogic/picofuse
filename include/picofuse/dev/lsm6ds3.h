/**
 * @file lsm6ds3.h
 * @brief ST LSM6DS3TR-C accelerometer and gyroscope interface.
 * @defgroup LSM6DS3 LSM6DS3
 * @ingroup Sensor
 *
 * The LSM6DS3TR-C measures acceleration, in g, and angular rate, in degrees
 * per second, on three axes each, and its own temperature, over I2C or SPI.
 * Both measure continuously, at their own data rates, once it's initialized.
 */
#pragma once

#include <picofuse/hid/event.h>
#include <picofuse/hw.h>
#include <stdbool.h>
#include <stdint.h>

///////////////////////////////////////////////////////////////////////////////
// CONSTANTS

/**
 * @def DEV_LSM6DS3_I2C_ADDR_PRIMARY
 * @ingroup LSM6DS3
 * @brief 7-bit I2C address when the SA0 pin is tied low, as on Pimoroni's
 * Multi-Sensor Stick.
 */
#define DEV_LSM6DS3_I2C_ADDR_PRIMARY 0x6A

/**
 * @def DEV_LSM6DS3_I2C_ADDR_SECONDARY
 * @ingroup LSM6DS3
 * @brief 7-bit I2C address when the SA0 pin is tied high.
 */
#define DEV_LSM6DS3_I2C_ADDR_SECONDARY 0x6B

/**
 * @def DEV_LSM6DS3_WHO_AM_I
 * @ingroup LSM6DS3
 * @brief An LSM6DS3TR-C's identity (see dev_lsm6ds3_who_am_i()).
 */
#define DEV_LSM6DS3_WHO_AM_I 0x6A

///////////////////////////////////////////////////////////////////////////////
// TYPES

/**
 * @brief Opaque LSM6DS3 handle.
 * @ingroup LSM6DS3
 */
typedef struct dev_lsm6ds3_t dev_lsm6ds3_t;

/**
 * @brief How often a sensor measures, or off.
 * @ingroup LSM6DS3
 */
typedef enum {
  dev_lsm6ds3_rate_off = 0,
  dev_lsm6ds3_rate_12_5hz = 1,
  dev_lsm6ds3_rate_26hz = 2,
  dev_lsm6ds3_rate_52hz = 3,
  dev_lsm6ds3_rate_104hz = 4,
  dev_lsm6ds3_rate_208hz = 5,
  dev_lsm6ds3_rate_416hz = 6,
  dev_lsm6ds3_rate_833hz = 7,
  dev_lsm6ds3_rate_1660hz = 8,
  dev_lsm6ds3_rate_3330hz = 9,
  dev_lsm6ds3_rate_6660hz = 10,
} dev_lsm6ds3_rate_t;

/**
 * @brief The accelerometer's full scale.
 * @ingroup LSM6DS3
 */
typedef enum {
  dev_lsm6ds3_accel_2g = 0,
  dev_lsm6ds3_accel_16g = 1,
  dev_lsm6ds3_accel_4g = 2,
  dev_lsm6ds3_accel_8g = 3,
} dev_lsm6ds3_accel_range_t;

/**
 * @brief The gyroscope's full scale, in degrees per second.
 * @ingroup LSM6DS3
 */
typedef enum {
  dev_lsm6ds3_gyro_245dps = 0,
  dev_lsm6ds3_gyro_500dps = 1,
  dev_lsm6ds3_gyro_1000dps = 2,
  dev_lsm6ds3_gyro_2000dps = 3,
  dev_lsm6ds3_gyro_125dps = 4,
} dev_lsm6ds3_gyro_range_t;

/**
 * @brief LSM6DS3 measurement values, on its X, Y and Z axes.
 * @ingroup LSM6DS3
 */
typedef struct {
  float accel_g[3];  ///< Acceleration in g, or 0 if it's off.
  float gyro_dps[3]; ///< Angular rate in degrees per second, or 0 if it's off.
  float temperature_c; ///< Its own temperature in degrees Celsius.
} dev_lsm6ds3_data_t;

/**
 * @brief LSM6DS3 configuration.
 * @ingroup LSM6DS3
 */
typedef struct {
  dev_lsm6ds3_rate_t accel_rate; ///< How often it measures acceleration.
  dev_lsm6ds3_accel_range_t accel_range; ///< Its full scale.
  dev_lsm6ds3_rate_t gyro_rate;        ///< How often it measures angular rate.
  dev_lsm6ds3_gyro_range_t gyro_range; ///< Its full scale.
} dev_lsm6ds3_config_t;

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

/** @name Lifecycle
 * @{ */

/**
 * @brief Fill a config with the defaults: both at 104 Hz, ±2 g and ±245 dps.
 * @ingroup LSM6DS3
 * @param config Config to fill.
 */
void dev_lsm6ds3_default_config(dev_lsm6ds3_config_t *config);

/**
 * @brief Initialize an LSM6DS3TR-C, which resets it, and starts it measuring,
 * waiting 100 ms for its first readings to settle.
 * @ingroup LSM6DS3
 * @param device Device I/O handle to communicate over, from hw_i2c_init*()
 * or hw_spi_init*() (see hw/i2c.h, hw/spi.h).
 * @param config Optional configuration. Pass NULL for defaults. One with
 * both off isn't taken.
 * @return Handle, or NULL if it isn't an LSM6DS3TR-C, or it fails. Release it
 * with dev_lsm6ds3_deinit().
 */
dev_lsm6ds3_t *dev_lsm6ds3_init(hw_deviceio_t *device,
                                const dev_lsm6ds3_config_t *config);

/**
 * @brief Deinitialize an LSM6DS3, which powers it down.
 * @ingroup LSM6DS3
 * @param lsm6ds3 Handle, or NULL.
 * The hw_deviceio_t it was initialized with is left open, since
 * dev_lsm6ds3_init() doesn't take ownership of it.
 */
void dev_lsm6ds3_deinit(dev_lsm6ds3_t *lsm6ds3);

/** @} */

///////////////////////////////////////////////////////////////////////////////
// PROPERTIES

/** @name Properties
 * @{ */

/**
 * @brief Get its identity, which is DEV_LSM6DS3_WHO_AM_I.
 * @ingroup LSM6DS3
 * @param lsm6ds3 Handle.
 * @return Identity, or 0 when the handle is NULL.
 */
uint8_t dev_lsm6ds3_who_am_i(const dev_lsm6ds3_t *lsm6ds3);

/**
 * @brief Calculate how often a measurement's made, for a configuration, which
 * is the slower sensor's, of those which are on.
 * @ingroup LSM6DS3
 * @param config Configuration, or NULL for defaults.
 * @return Interval in milliseconds, rounded up, which is 10 for the defaults,
 * or 0 if both are off.
 */
uint32_t
dev_lsm6ds3_measurement_interval_ms(const dev_lsm6ds3_config_t *config);

/** @} */

///////////////////////////////////////////////////////////////////////////////
// METHODS

/** @name Methods
 * @{ */

/**
 * @brief Read a new measurement, waiting for it.
 * @ingroup LSM6DS3
 * @param lsm6ds3 Handle.
 * @param data Structure to receive the values.
 * @retval true Read succeeded.
 * @retval false Read failed, or there wasn't a new measurement in time.
 */
bool dev_lsm6ds3_read(dev_lsm6ds3_t *lsm6ds3, dev_lsm6ds3_data_t *data);

/**
 * @brief Register an LSM6DS3 as a HID sensor, which samples it on an interval
 * and publishes its readings as metric events.
 * @ingroup LSM6DS3
 * @param instance HID instance that owns the registration.
 * @param lsm6ds3 Handle, from dev_lsm6ds3_init().
 * @param interval_ms Time between the starts of samples, in milliseconds.
 * 0 is 5000 ms. It's at least a measurement's interval and a margin.
 * @param userdata Opaque user data retrievable via hid_device_userdata() on
 * the returned device. To reach @p lsm6ds3 itself instead, use
 * hid_device_handle().
 * @return Registered HID device, named `"lsm6ds3"`, of class
 * hid_class_sensor, or `NULL` on failure.
 * Each sample publishes hid_event_type_metric events: `"accel_x"`,
 * `"accel_y"` and `"accel_z"` (`"g"`), `"gyro_x"`, `"gyro_y"` and `"gyro_z"`
 * (`"dps"`), leaving out a sensor which is off, and `"temp"` (`"C"`). Every
 * sample is published, changed or not. A sample waits for a new measurement,
 * without a poll waiting. Don't call dev_lsm6ds3_read() on @p lsm6ds3 while
 * it's registered. hid_deregister() leaves @p lsm6ds3 initialized: release it
 * with dev_lsm6ds3_deinit() afterwards.
 */
hid_device_t *dev_lsm6ds3_register_hid(hid_t *instance, dev_lsm6ds3_t *lsm6ds3,
                                       uint32_t interval_ms, void *userdata);

/** @} */

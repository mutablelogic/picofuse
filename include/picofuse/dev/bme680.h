/**
 * @file bme680.h
 * @brief Bosch BME680 environmental sensor interface.
 * @defgroup BME680 BME680
 * @ingroup Sensor
 */
#pragma once

#include <picofuse/hid/event.h>
#include <picofuse/hw.h>
#include <stdbool.h>
#include <stdint.h>

///////////////////////////////////////////////////////////////////////////////
// CONSTANTS

/**
 * @def DEV_BME680_I2C_ADDR_PRIMARY
 * @ingroup BME680
 * @brief 7-bit I2C address when the SDO pin is tied low.
 */
#define DEV_BME680_I2C_ADDR_PRIMARY 0x76

/**
 * @def DEV_BME680_I2C_ADDR_SECONDARY
 * @ingroup BME680
 * @brief 7-bit I2C address when the SDO pin is tied high.
 */
#define DEV_BME680_I2C_ADDR_SECONDARY 0x77

/**
 * @def DEV_BME680_CHIP_ID
 * @ingroup BME680
 * @brief Expected value of the chip ID register, used by dev_bme680_init()
 * to confirm a BME680 is actually present before returning a handle.
 */
#define DEV_BME680_CHIP_ID 0x61

/**
 * @def DEV_BME680_REG_CHIP_ID
 * @ingroup BME680
 * @brief Register holding the chip ID (see DEV_BME680_CHIP_ID).
 */
#define DEV_BME680_REG_CHIP_ID 0xD0u

/**
 * @def DEV_BME680_REG_VARIANT_ID
 * @ingroup BME680
 * @brief Register holding the chip variant (see DEV_BME680_VARIANT_GAS_LOW,
 * DEV_BME680_VARIANT_GAS_HIGH).
 */
#define DEV_BME680_REG_VARIANT_ID 0xF0u

/**
 * @def DEV_BME680_REG_SOFT_RESET
 * @ingroup BME680
 * @brief Register that triggers a soft reset when DEV_BME680_SOFT_RESET_CMD
 * is written to it.
 */
#define DEV_BME680_REG_SOFT_RESET 0xE0u

/**
 * @def DEV_BME680_REG_FIELD0
 * @ingroup BME680
 * @brief First register of the sensor data field read by dev_bme680_read().
 */
#define DEV_BME680_REG_FIELD0 0x1Du

/**
 * @def DEV_BME680_REG_RES_HEAT0
 * @ingroup BME680
 * @brief First heater resistance register, for the gas heater profile.
 */
#define DEV_BME680_REG_RES_HEAT0 0x5Au

/**
 * @def DEV_BME680_REG_GAS_WAIT0
 * @ingroup BME680
 * @brief First heater duration register, for the gas heater profile.
 */
#define DEV_BME680_REG_GAS_WAIT0 0x64u

/**
 * @def DEV_BME680_REG_CTRL_GAS_0
 * @ingroup BME680
 * @brief Gas heater control register.
 */
#define DEV_BME680_REG_CTRL_GAS_0 0x70u

/**
 * @def DEV_BME680_REG_CTRL_GAS_1
 * @ingroup BME680
 * @brief Gas measurement/heater-profile-selection control register.
 */
#define DEV_BME680_REG_CTRL_GAS_1 0x71u

/**
 * @def DEV_BME680_REG_CTRL_HUM
 * @ingroup BME680
 * @brief Humidity oversampling control register.
 */
#define DEV_BME680_REG_CTRL_HUM 0x72u

/**
 * @def DEV_BME680_REG_CTRL_MEAS
 * @ingroup BME680
 * @brief Temperature/pressure oversampling and power-mode control register.
 */
#define DEV_BME680_REG_CTRL_MEAS 0x74u

/**
 * @def DEV_BME680_REG_CONFIG
 * @ingroup BME680
 * @brief IIR filter control register.
 */
#define DEV_BME680_REG_CONFIG 0x75u

/**
 * @def DEV_BME680_REG_COEFF1
 * @ingroup BME680
 * @brief First byte of the first calibration coefficient block.
 */
#define DEV_BME680_REG_COEFF1 0x8Au

/**
 * @def DEV_BME680_REG_COEFF2
 * @ingroup BME680
 * @brief First byte of the second calibration coefficient block.
 */
#define DEV_BME680_REG_COEFF2 0xE1u

/**
 * @def DEV_BME680_REG_COEFF3
 * @ingroup BME680
 * @brief First byte of the third calibration coefficient block.
 */
#define DEV_BME680_REG_COEFF3 0x00u

/**
 * @def DEV_BME680_SOFT_RESET_CMD
 * @ingroup BME680
 * @brief Value that triggers a soft reset when written to
 * DEV_BME680_REG_SOFT_RESET.
 */
#define DEV_BME680_SOFT_RESET_CMD 0xB6u

/**
 * @def DEV_BME680_VARIANT_GAS_LOW
 * @ingroup BME680
 * @brief Chip variant value read from DEV_BME680_REG_VARIANT_ID on earlier
 * BME680 units, using the "low" gas resistance compensation formula.
 */
#define DEV_BME680_VARIANT_GAS_LOW 0x00u

/**
 * @def DEV_BME680_VARIANT_GAS_HIGH
 * @ingroup BME680
 * @brief Chip variant value read from DEV_BME680_REG_VARIANT_ID on later
 * BME680 units, using the "high" gas resistance compensation formula.
 */
#define DEV_BME680_VARIANT_GAS_HIGH 0x01u

///////////////////////////////////////////////////////////////////////////////
// TYPES

/**
 * @brief Opaque BME680 handle.
 * @ingroup BME680
 */
typedef struct dev_bme680_t dev_bme680_t;

/**
 * @brief Oversampling rate for a BME680 measurement channel (temperature,
 * pressure, or humidity).
 * @ingroup BME680
 */
typedef enum {
  dev_bme680_oversampling_skip = 0,
  dev_bme680_oversampling_1x = 1,
  dev_bme680_oversampling_2x = 2,
  dev_bme680_oversampling_4x = 3,
  dev_bme680_oversampling_8x = 4,
  dev_bme680_oversampling_16x = 5,
} dev_bme680_oversampling_t;

/**
 * @brief IIR filter coefficient applied to BME680 temperature/pressure
 * readings.
 * @ingroup BME680
 */
typedef enum {
  dev_bme680_iir_filter_off = 0,
  dev_bme680_iir_filter_1 = 1,
  dev_bme680_iir_filter_3 = 2,
  dev_bme680_iir_filter_7 = 3,
  dev_bme680_iir_filter_15 = 4,
  dev_bme680_iir_filter_31 = 5,
  dev_bme680_iir_filter_63 = 6,
  dev_bme680_iir_filter_127 = 7,
} dev_bme680_iir_filter_t;

/**
 * @brief Target heater plate temperature for the BME680 gas sensor, in
 * degrees Celsius.
 * @ingroup BME680
 */
typedef enum {
  dev_bme680_heater_temp_200c = 200,
  dev_bme680_heater_temp_250c = 250,
  dev_bme680_heater_temp_300c = 300,
  dev_bme680_heater_temp_320c = 320,
  dev_bme680_heater_temp_350c = 350,
  dev_bme680_heater_temp_400c = 400,
} dev_bme680_heater_temp_t;

/**
 * @brief Gas heater conditioning duration for the BME680 gas sensor, in
 * milliseconds.
 * @ingroup BME680
 */
typedef enum {
  dev_bme680_heater_dur_50ms = 50,
  dev_bme680_heater_dur_100ms = 100,
  dev_bme680_heater_dur_120ms = 120,
  dev_bme680_heater_dur_150ms = 150,
  dev_bme680_heater_dur_200ms = 200,
} dev_bme680_heater_duration_t;

/**
 * @brief Ambient temperature used by the BME680 to compute gas heater
 * control parameters, in degrees Celsius.
 * @ingroup BME680
 */
typedef enum {
  dev_bme680_ambient_temp_0c = 0,
  dev_bme680_ambient_temp_10c = 10,
  dev_bme680_ambient_temp_20c = 20,
  dev_bme680_ambient_temp_25c = 25,
  dev_bme680_ambient_temp_30c = 30,
  dev_bme680_ambient_temp_35c = 35,
  dev_bme680_ambient_temp_40c = 40,
} dev_bme680_ambient_temp_t;

/**
 * @brief Whether the BME680's gas heater is enabled.
 * @ingroup BME680
 */
typedef enum {
  dev_bme680_gas_disabled = 0,
  dev_bme680_gas_enabled = 1,
} dev_bme680_gas_mode_t;

/**
 * @brief BME680 measurement values.
 * @ingroup BME680
 */
typedef struct {
  float temperature_c;       ///< Temperature in degrees Celsius.
  float pressure_pa;         ///< Pressure in pascals.
  float humidity_pct;        ///< Relative humidity in percent.
  float gas_resistance_ohms; ///< Gas resistance in ohms.
} dev_bme680_data_t;

/**
 * @brief BME680 runtime configuration.
 * @ingroup BME680
 *
 * Oversampling/filter fields use strongly typed enums.
 */
typedef struct {
  dev_bme680_oversampling_t os_temp;   ///< Temperature oversampling.
  dev_bme680_oversampling_t os_press;  ///< Pressure oversampling.
  dev_bme680_oversampling_t os_hum;    ///< Humidity oversampling.
  dev_bme680_iir_filter_t iir_filter;  ///< IIR filter coefficient.
  dev_bme680_heater_temp_t heater_temp_c;      ///< Gas heater target temperature.
  dev_bme680_heater_duration_t heater_duration_ms; ///< Gas heater duration.
  dev_bme680_ambient_temp_t ambient_temp_c; ///< Ambient temperature, used by
                                            ///< the heater resistance
                                            ///< calculation.
  dev_bme680_gas_mode_t gas_mode; ///< Whether the gas heater is enabled.
} dev_bme680_config_t;

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

/** @name Lifecycle
 * @{ */

/**
 * @brief Fill a BME680 config struct with safe defaults.
 * @ingroup BME680
 * @param config Config structure to initialize.
 */
void dev_bme680_default_config(dev_bme680_config_t *config);

/**
 * @brief Initialize a BME680 sensor.
 * @ingroup BME680
 * @param device Device I/O handle to communicate over, from hw_i2c_init*()
 * or hw_spi_init*() (see hw/i2c.h, hw/spi.h).
 * @param config Optional configuration. Pass NULL for defaults.
 * @return BME680 handle, or NULL on failure. Release it with
 * dev_bme680_deinit().
 */
dev_bme680_t *dev_bme680_init(hw_deviceio_t *device,
                              const dev_bme680_config_t *config);

/**
 * @brief Deinitialize a BME680 sensor.
 * @ingroup BME680
 * @param bme680 BME680 handle.
 *
 * Releases `bme680` itself only - the hw_deviceio_t it was initialized with
 * is left open, since dev_bme680_init() doesn't take ownership of it.
 */
void dev_bme680_deinit(dev_bme680_t *bme680);

/** @} */

///////////////////////////////////////////////////////////////////////////////
// PROPERTIES

/** @name Properties
 * @{ */

/**
 * @brief Get the detected chip ID.
 * @ingroup BME680
 * @param bme680 BME680 handle.
 * @return Chip ID, or 0 when handle is invalid.
 */
uint8_t dev_bme680_chip_id(const dev_bme680_t *bme680);

/**
 * @brief Calculate how long a measurement takes to complete for a given
 * configuration.
 * @ingroup BME680
 * @param config Configuration to calculate for. Pass NULL to use defaults.
 * @return Expected measurement duration in milliseconds.
 *
 * Oversampling settings determine the temperature/pressure/humidity
 * conversion time; when `config->gas_mode` is `dev_bme680_gas_enabled`,
 * `config->heater_duration_ms` is added on top, since the gas heater and
 * the TPH conversion don't run concurrently. dev_bme680_read() already
 * accounts for this internally when polling for a result - this is for a
 * caller that wants to know the figure itself (e.g. to pick a sensible
 * polling interval elsewhere).
 */
uint32_t dev_bme680_measurement_duration_ms(const dev_bme680_config_t *config);

/** @} */

///////////////////////////////////////////////////////////////////////////////
// METHODS

/** @name Methods
 * @{ */

/**
 * @brief Read sensor data from BME680.
 * @ingroup BME680
 * @param bme680 BME680 handle.
 * @param data Structure to receive sensor values.
 * @retval true Read succeeded.
 * @retval false Read failed.
 */
bool dev_bme680_read(dev_bme680_t *bme680, dev_bme680_data_t *data);

/**
 * @brief Register a BME680 as a HID sensor, which samples it on an interval
 * and publishes its readings as metric events.
 * @ingroup BME680
 * @param instance HID instance that owns the registration.
 * @param bme680 BME680 handle, from dev_bme680_init().
 * @param interval_ms Time between the starts of samples, in milliseconds.
 * 0 is 5000 ms. It's at least a measurement's duration (see
 * dev_bme680_measurement_duration_ms()) and a margin.
 * @param userdata Opaque user data retrievable via hid_device_userdata() on
 * the returned device. To reach @p bme680 itself instead, use
 * hid_device_handle().
 * @return Registered HID device descriptor, named `"bme680"`, of class
 * hid_class_sensor, or `NULL` on failure.
 *
 * Each sample publishes hid_event_type_metric events: `"temp"` (`"C"`),
 * `"pressure"` (`"Pa"`), `"humidity"` (`"%"`) and, when the gas heater is
 * enabled and its reading is valid, `"gas"` (`"ohm"`). Every sample is
 * published, changed or not.
 *
 * A poll never waits for the sensor: a measurement is started on one poll
 * and read on a later one, once it's done, so HID polls the device about as
 * often as a measurement takes. Don't call dev_bme680_read() on @p bme680
 * while it's registered.
 *
 * hid_deregister() leaves @p bme680 initialized: release it with
 * dev_bme680_deinit() afterwards.
 */
hid_device_t *dev_bme680_register_hid(hid_t *instance, dev_bme680_t *bme680,
                                      uint32_t interval_ms, void *userdata);

/** @} */

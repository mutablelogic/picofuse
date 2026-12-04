/**
 * @file ltr559.h
 * @brief Lite-On LTR-559 light and proximity sensor interface.
 * @defgroup LTR559 LTR559
 * @ingroup Sensor
 *
 * The LTR-559 measures ambient light, in lux, from two photodiodes, one of
 * which sees infrared only, and proximity, from the infrared its own LED
 * reflects off something near, on I2C. Both measure continuously, once it's
 * initialized.
 */
#pragma once

#include <picofuse/hid/event.h>
#include <picofuse/hw.h>
#include <stdbool.h>
#include <stdint.h>

///////////////////////////////////////////////////////////////////////////////
// CONSTANTS

/**
 * @def DEV_LTR559_I2C_ADDR
 * @ingroup LTR559
 * @brief Its 7-bit I2C address, which is fixed.
 */
#define DEV_LTR559_I2C_ADDR 0x23

/**
 * @def DEV_LTR559_PART_ID
 * @ingroup LTR559
 * @brief Its part number, in the top four bits of dev_ltr559_part_id(), with
 * its revision in the bottom four.
 */
#define DEV_LTR559_PART_ID 0x90

///////////////////////////////////////////////////////////////////////////////
// TYPES

/**
 * @brief Opaque LTR559 handle.
 * @ingroup LTR559
 */
typedef struct dev_ltr559_t dev_ltr559_t;

/**
 * @brief Ambient light gain, and the range of lux it measures.
 * @ingroup LTR559
 */
typedef enum {
  dev_ltr559_gain_1x = 0,  ///< 1 to 64k lux
  dev_ltr559_gain_2x = 1,  ///< 0.5 to 32k lux
  dev_ltr559_gain_4x = 2,  ///< 0.25 to 16k lux
  dev_ltr559_gain_8x = 3,  ///< 0.125 to 8k lux
  dev_ltr559_gain_48x = 6, ///< 0.02 to 1.3k lux
  dev_ltr559_gain_96x = 7, ///< 0.01 to 600 lux
} dev_ltr559_gain_t;

/**
 * @brief How long ambient light is measured for. A measurement's made as
 * often as the time it takes, or the next of 50, 100, 200 or 500 ms.
 * @ingroup LTR559
 */
typedef enum {
  dev_ltr559_integration_100ms = 0,
  dev_ltr559_integration_50ms = 1,
  dev_ltr559_integration_200ms = 2,
  dev_ltr559_integration_400ms = 3,
  dev_ltr559_integration_150ms = 4,
  dev_ltr559_integration_250ms = 5,
  dev_ltr559_integration_300ms = 6,
  dev_ltr559_integration_350ms = 7,
} dev_ltr559_integration_t;

/**
 * @brief LTR559 measurement values.
 * @ingroup LTR559
 */
typedef struct {
  float lux;          ///< Ambient light in lux.
  uint16_t ch0;       ///< Visible and infrared, as counted.
  uint16_t ch1;       ///< Infrared, as counted.
  uint16_t proximity; ///< From 0, nothing near, to 2047, or 0 if it's off.
} dev_ltr559_data_t;

/**
 * @brief LTR559 configuration.
 * @ingroup LTR559
 */
typedef struct {
  dev_ltr559_gain_t gain;               ///< Ambient light gain.
  dev_ltr559_integration_t integration; ///< Ambient light integration time.
  bool proximity;                       ///< Whether proximity's measured.
} dev_ltr559_config_t;

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

/** @name Lifecycle
 * @{ */

/**
 * @brief Fill a config with the defaults: 4x gain, measured for 100 ms, and
 * proximity.
 * @ingroup LTR559
 * @param config Config to fill.
 */
void dev_ltr559_default_config(dev_ltr559_config_t *config);

/**
 * @brief Initialize an LTR559, which resets it, and starts it measuring.
 * @ingroup LTR559
 * @param device I2C device, from hw_i2c_init*() (see hw/i2c.h).
 * @param config Optional configuration. Pass NULL for defaults.
 * @return Handle, or NULL if it isn't an LTR559, or it fails. Release it with
 * dev_ltr559_deinit().
 */
dev_ltr559_t *dev_ltr559_init(hw_deviceio_t *device,
                              const dev_ltr559_config_t *config);

/**
 * @brief Deinitialize an LTR559, which puts it in standby.
 * @ingroup LTR559
 * @param ltr559 Handle, or NULL.
 * The hw_deviceio_t it was initialized with is left open, since
 * dev_ltr559_init() doesn't take ownership of it.
 */
void dev_ltr559_deinit(dev_ltr559_t *ltr559);

/** @} */

///////////////////////////////////////////////////////////////////////////////
// PROPERTIES

/** @name Properties
 * @{ */

/**
 * @brief Get the part ID, whose top four bits are DEV_LTR559_PART_ID.
 * @ingroup LTR559
 * @param ltr559 Handle.
 * @return Part ID, or 0 when the handle is NULL.
 */
uint8_t dev_ltr559_part_id(const dev_ltr559_t *ltr559);

/**
 * @brief Calculate how often ambient light is measured, for a configuration.
 * @ingroup LTR559
 * @param config Configuration, or NULL for defaults.
 * @return Interval in milliseconds, which is 100 for the defaults.
 */
uint32_t dev_ltr559_measurement_interval_ms(const dev_ltr559_config_t *config);

/** @} */

///////////////////////////////////////////////////////////////////////////////
// METHODS

/** @name Methods
 * @{ */

/**
 * @brief Read a new measurement, waiting for it.
 * @ingroup LTR559
 * @param ltr559 Handle.
 * @param data Structure to receive the values.
 * @retval true Read succeeded.
 * @retval false Read failed, or there wasn't a new measurement in time.
 * Lux is calculated with Lite-On's formula, from the ratio of infrared to
 * visible light, and is 0 for light which is almost all infrared.
 */
bool dev_ltr559_read(dev_ltr559_t *ltr559, dev_ltr559_data_t *data);

/**
 * @brief Register an LTR559 as a HID sensor, which samples it on an interval
 * and publishes its readings as metric events.
 * @ingroup LTR559
 * @param instance HID instance that owns the registration.
 * @param ltr559 Handle, from dev_ltr559_init().
 * @param interval_ms Time between the starts of samples, in milliseconds.
 * 0 is 5000 ms. It's at least a measurement's interval and a margin.
 * @param userdata Opaque user data retrievable via hid_device_userdata() on
 * the returned device. To reach @p ltr559 itself instead, use
 * hid_device_handle().
 * @return Registered HID device, named `"ltr559"`, of class hid_class_sensor,
 * or `NULL` on failure.
 * Each sample publishes hid_event_type_metric events: `"light"` (`"lux"`)
 * and, when it's measured, `"proximity"` (`""`), from 0 to 2047. Every sample
 * is published, changed or not. A sample waits for a new measurement, without
 * a poll waiting. Don't call dev_ltr559_read() on @p ltr559 while it's
 * registered. hid_deregister() leaves @p ltr559 initialized: release it with
 * dev_ltr559_deinit() afterwards.
 */
hid_device_t *dev_ltr559_register_hid(hid_t *instance, dev_ltr559_t *ltr559,
                                      uint32_t interval_ms, void *userdata);

/** @} */

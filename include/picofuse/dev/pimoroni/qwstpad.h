/**
 * @file qwstpad.h
 * @brief Pimoroni's Qw/ST Pad, a game pad on I2C.
 * @defgroup QwSTPad Qw/ST Pad
 * @ingroup TCA9555
 *
 * Ten buttons and four LEDs, on a TCA9555 GPIO expander (see tca9555.h), on a
 * Qw/ST (Qwiic, STEMMA QT) connector. Its interrupt isn't on the connector,
 * so its buttons are read by a poll.
 */
#pragma once

#include <picofuse/hid.h>
#include <picofuse/hw.h>
#include <stdbool.h>
#include <stdint.h>

///////////////////////////////////////////////////////////////////////////////
// CONSTANTS

/**
 * @def DEV_QWSTPAD_I2C_ADDR
 * @ingroup QwSTPad
 * @brief 7-bit I2C address with its address pads open. Closing them makes it
 * 0x23, 0x25 or 0x27, so four can share a bus.
 */
#define DEV_QWSTPAD_I2C_ADDR 0x21

/**
 * @brief Its buttons, as bits of dev_qwstpad_buttons()'s value, which are the
 * TCA9555's pins.
 * @ingroup QwSTPad
 */
typedef enum {
  DEV_QWSTPAD_UP = (1u << 1),
  DEV_QWSTPAD_LEFT = (1u << 2),
  DEV_QWSTPAD_RIGHT = (1u << 3),
  DEV_QWSTPAD_DOWN = (1u << 4),
  DEV_QWSTPAD_MINUS = (1u << 5),
  DEV_QWSTPAD_PLUS = (1u << 11),
  DEV_QWSTPAD_B = (1u << 12),
  DEV_QWSTPAD_Y = (1u << 13),
  DEV_QWSTPAD_A = (1u << 14),
  DEV_QWSTPAD_X = (1u << 15),
} dev_qwstpad_button_t;

///////////////////////////////////////////////////////////////////////////////
// TYPES

/**
 * @brief An opaque Qw/ST Pad handle.
 * @ingroup QwSTPad
 */
typedef struct dev_qwstpad_t dev_qwstpad_t;

/**
 * @brief Its buttons' options, for dev_qwstpad_register_hid(). Zero for each
 * is its default.
 * @ingroup QwSTPad
 */
typedef struct {
  uint16_t interval_ms;        ///< How often its buttons are read: 0 for 10ms
  uint16_t repeat_interval_ms; ///< While a button's held, it's pressed again,
                               ///< with `hid_state_repeat`, this often, or
                               ///< never if 0
  uint16_t repeat_delay_ms;    ///< How long it's held before it first repeats:
                               ///< 0 for 500ms
} dev_qwstpad_config_t;

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

/** @name Lifecycle
 * @{ */

/**
 * @brief Initialize a Qw/ST Pad, with its LEDs off.
 * @ingroup QwSTPad
 * @param device I2C device for the pad, such as from hw_i2c_init_default()
 * with DEV_QWSTPAD_I2C_ADDR. It isn't released by dev_qwstpad_deinit().
 * @return A handle, or `NULL` if the pad doesn't answer, or there's no memory.
 */
dev_qwstpad_t *dev_qwstpad_init(hw_deviceio_t *device);

/**
 * @brief Release a Qw/ST Pad's handle, with its LEDs off.
 * @ingroup QwSTPad
 * @param pad The handle, or `NULL`.
 */
void dev_qwstpad_deinit(dev_qwstpad_t *pad);

/** @} */

///////////////////////////////////////////////////////////////////////////////
// METHODS

/** @name Methods
 * @{ */

/**
 * @brief Read its buttons.
 * @ingroup QwSTPad
 * @param pad The handle.
 * @param buttons Set to a bit for each button which is held (see
 * dev_qwstpad_button_t).
 * @return `true`, or `false` if the transfer failed.
 */
bool dev_qwstpad_buttons(dev_qwstpad_t *pad, uint16_t *buttons);

/**
 * @brief Set its LEDs.
 * @ingroup QwSTPad
 * @param pad The handle.
 * @param leds A bit for each LED which is lit, from bit 0, the LED marked 1,
 * to bit 3.
 * @return `true`, or `false` if the transfer failed.
 */
bool dev_qwstpad_set_leds(dev_qwstpad_t *pad, uint8_t leds);

/**
 * @brief Register its buttons as a HID device, which HID polls.
 * @ingroup QwSTPad
 * @param instance HID instance that owns the registration.
 * @param pad The handle, from dev_qwstpad_init().
 * @param config Its options, or `NULL` for the defaults.
 * @param userdata Opaque user data retrievable via hid_device_userdata(). To
 * reach @p pad instead, use hid_device_handle().
 * @return The HID device, named `"qwstpad"`, of class hid_class_joystick, or
 * `NULL` on failure.
 *
 * A press reports its key with `hid_state_on`, and a release the same with
 * `hid_state_off`: @ref KEYCODE_UP, @ref KEYCODE_DOWN, @ref KEYCODE_LEFT,
 * @ref KEYCODE_RIGHT, @ref KEYCODE_A, @ref KEYCODE_B, @ref KEYCODE_X,
 * @ref KEYCODE_Y, @ref KEYCODE_KPPLUS and @ref KEYCODE_KPMINUS. With a repeat
 * interval, the button pressed last repeats while it's held, as a keyboard's
 * key does.
 *
 * hid_deregister() leaves @p pad initialized: release it with
 * dev_qwstpad_deinit() afterwards.
 */
hid_device_t *dev_qwstpad_register_hid(hid_t *instance, dev_qwstpad_t *pad,
                                       const dev_qwstpad_config_t *config,
                                       void *userdata);

/** @} */

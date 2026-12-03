#include "private.h"
#include <picofuse/hid.h>
#include <picofuse/hw.h>
#include <picofuse/sys.h>
#include <stddef.h>
#include <string.h>

/**
 * @def HID_GPIO_DEBOUNCE_MS
 * @brief Minimum time between accepted edges on the same gpio-backed HID
 * device. A mechanical switch's contacts bounce for a few milliseconds
 * around each physical transition, generating many rapid rising/falling
 * IRQs for what is really a single press or release - well under any real
 * human press/release cadence, so filtering edges this close together
 * loses nothing but bounce. Override at compile time if a specific input
 * needs otherwise, e.g. `-DHID_GPIO_DEBOUNCE_MS=5` for a clean (non-bouncy)
 * logic-level input.
 */
#ifndef HID_GPIO_DEBOUNCE_MS
#define HID_GPIO_DEBOUNCE_MS 20u
#endif

///////////////////////////////////////////////////////////////////////////////
// GLOBALS

static const char *_hid_gpio_name = "gpio-input";

///////////////////////////////////////////////////////////////////////////////
// FORWARD DECLARATIONS

static bool _hid_gpio_device_deinit(hid_device_t *device, void *userdata);

static const hid_device_callbacks_t _hid_gpio_device_callbacks = {
    .deinit = _hid_gpio_device_deinit,
};

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

///////////////////////////////////////////////////////////////////////////////
// CALLBACKS

// Each gpio-backed HID device's pin's callback, with the device as its
// userdata. May run in an interrupt (see hw_gpio_callback_t). It's stopped,
// and any being called has finished, before the device is released, as
// hw_gpio_deinit() in its deinit stops it; its fields are read under the lock,
// which registration writes them under.
//
// Also debounces here, reusing last_event_ms (otherwise meaningless for a
// gpio device - it has no .read callback, so hid_poll()'s own polling-
// interval use of that field never applies to it) as "time of the last
// accepted edge" rather than "time of the last poll". Debouncing at the
// source like this - not just downstream in whatever consumes the
// resulting hid_event_type_keycode events - matters on real hardware: an
// un-debounced button can produce enough bounce-driven events between one
// physical press and the next dispatch that the fixed-size event pool
// (HID_EVENT_CAPACITY) fills up before the consumer can keep up,
// especially with only a single runloop worker draining it (see
// hid_event_queue_keycode()'s own "event pool exhausted" log line if this
// ever happens again).
static void _hid_gpio_callback(hw_gpio_t *gpio, hw_gpio_event_t event, void *userdata) {
  (void)gpio;
  hid_device_t *device = userdata;
  uint64_t now = sys_timestamp_ms();

  _HID_LOCK();
  bool invert = device->gpio_invert;
  uint16_t keycode = device->keycode;
  bool debounced = device->last_event_ms != 0 &&
                   (now - device->last_event_ms) < HID_GPIO_DEBOUNCE_MS;
  if (!debounced) {
    device->last_event_ms = now;
  }
  _HID_UNLOCK();

  if (debounced) {
    return;
  }

  hid_state_t rising_state = invert ? hid_state_off : hid_state_on;
  hid_state_t falling_state = invert ? hid_state_on : hid_state_off;

  if ((event & hw_gpio_rising) != 0) {
    hid_event_queue_keycode(device, rising_state, keycode);
  }
  if ((event & hw_gpio_falling) != 0) {
    hid_event_queue_keycode(device, falling_state, keycode);
  }
}

static bool _hid_gpio_device_deinit(hid_device_t *device, void *userdata) {
  (void)userdata; // the caller's own data now - see hid_device_userdata()

  hw_gpio_t *gpio;
  memcpy(&gpio, device->context, sizeof(gpio));
  hw_gpio_deinit(gpio); // its callback's stopped
  return true;
}

// Wrap an already-initialized gpio handle as a HID device. Shared tail for
// _hid_register_gpio_mode() below (which creates the handle itself from
// bank/pin/mode) and userbutton.c's hid_register_user_button() (which gets
// an already-initialized handle from hw_gpio_init_userbutton()).
hid_device_t *_hid_register_gpio(hid_t *instance, hw_gpio_t *gpio,
                                 uint16_t keycode, bool invert,
                                 void *userdata) {
  uint32_t id =
      ((uint32_t)hw_gpio_bank(gpio) << 16) | (uint32_t)hw_gpio_pin(gpio);
  hid_device_t *device = hid_register(instance, _hid_gpio_name, id,
                                      hid_type_gpio, hid_class_unknown, 0,
                                      userdata, _hid_gpio_device_callbacks);
  if (device == NULL) {
    hw_gpio_deinit(gpio);
    return NULL;
  }

  // Locked to match _hid_gpio_callback()'s own locked read of keycode/
  // gpio_invert - see its comment for why. context isn't read by that
  // callback, but is set here under the same lock for consistency (and
  // because hid_device_handle() reads it without one of its own - see its
  // doc on why that's fine for a write that happens exactly once, before
  // the device is deregistered).
  _HID_LOCK();
  device->keycode = keycode;
  device->gpio_invert = invert;
  memcpy(device->context, &gpio, sizeof(gpio));
  _HID_UNLOCK();

  if (!hw_gpio_set_callback(gpio, _hid_gpio_callback, device)) {
    hid_deregister(instance, device); // which deinitializes the pin
    return NULL;
  }
  return device;
}

// Shared by hid_register_gpio_input()/_pullup()/_pulldown() below.
static hid_device_t *_hid_register_gpio_mode(hid_t *instance, uint8_t bank,
                                             uint8_t pin, uint16_t keycode,
                                             hw_gpio_mode_t mode, bool invert,
                                             void *userdata) {
  hw_gpio_t *gpio = hw_gpio_init(bank, pin, mode);
  if (gpio == NULL) {
    sys_debugf("hid", "gpio register failed: bank=%u pin=%u mode=%u",
               (unsigned)bank, (unsigned)pin, (unsigned)mode);
    return NULL;
  }
  return _hid_register_gpio(instance, gpio, keycode, invert, userdata);
}

///////////////////////////////////////////////////////////////////////////////
// METHODS

hid_device_t *hid_register_gpio_input(hid_t *instance, uint8_t bank,
                                      uint8_t pin, uint16_t keycode,
                                      void *userdata) {
  return _hid_register_gpio_mode(instance, bank, pin, keycode, hw_gpio_input,
                                 false, userdata);
}

hid_device_t *hid_register_gpio_pullup(hid_t *instance, uint8_t bank,
                                       uint8_t pin, uint16_t keycode,
                                       bool invert, void *userdata) {
  return _hid_register_gpio_mode(instance, bank, pin, keycode, hw_gpio_pullup,
                                 invert, userdata);
}

hid_device_t *hid_register_gpio_pulldown(hid_t *instance, uint8_t bank,
                                         uint8_t pin, uint16_t keycode,
                                         bool invert, void *userdata) {
  return _hid_register_gpio_mode(instance, bank, pin, keycode,
                                 hw_gpio_pulldown, invert, userdata);
}

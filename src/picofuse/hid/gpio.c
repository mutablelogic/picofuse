#include "private.h"
#include <picofuse/hid.h>
#include <picofuse/hw.h>
#include <picofuse/sys.h>
#include <stddef.h>
#include <string.h>

/**
 * @def HID_GPIO_DEBOUNCE_MS
 * @brief Each gpio-backed HID device's minimum time between accepted edges,
 * unless its config sets otherwise (see hid_gpio_config_t). A mechanical
 * switch's contacts bounce for a few milliseconds around each physical
 * transition, generating many rapid rising/falling IRQs for what is really a
 * single press or release - well under any real human press/release cadence,
 * so filtering edges this close together loses nothing but bounce.
 */
#ifndef HID_GPIO_DEBOUNCE_MS
#define HID_GPIO_DEBOUNCE_MS 20u
#endif

/**
 * @def HID_GPIO_REPEAT_DELAY_MS
 * @brief How long a gpio-backed HID device which repeats is held before it
 * first does, unless its config sets otherwise (see hid_gpio_config_t).
 */
#ifndef HID_GPIO_REPEAT_DELAY_MS
#define HID_GPIO_REPEAT_DELAY_MS 500u
#endif

///////////////////////////////////////////////////////////////////////////////
// GLOBALS

static const char *_hid_gpio_name = "gpio-input";

///////////////////////////////////////////////////////////////////////////////
// FORWARD DECLARATIONS

static bool _hid_gpio_device_read(hid_device_t *device, void *userdata);
static bool _hid_gpio_device_deinit(hid_device_t *device, void *userdata);

static const hid_device_callbacks_t _hid_gpio_device_callbacks = {
    .read = _hid_gpio_device_read,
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
// Also debounces here, as gpio_edge_ms is the last edge accepted. Debouncing
// at the source like this - not just downstream in whatever consumes the
// resulting hid_event_type_keycode events - matters on real hardware: an
// un-debounced button can produce enough bounce-driven events between one
// physical press and the next dispatch that the fixed-size event pool
// (HID_EVENT_CAPACITY) fills up before the consumer can keep up,
// especially with only a single runloop worker draining it (see
// hid_event_queue_keycode()'s own "event pool exhausted" log line if this
// ever happens again). An edge which is ignored may have been the last, so
// every edge has the pin read once the bouncing's over, by
// _hid_gpio_device_read().
static void _hid_gpio_callback(hw_gpio_t *gpio, hw_gpio_event_t event, void *userdata) {
  (void)gpio;
  hid_device_t *device = userdata;
  uint64_t now = sys_timestamp_ms();

  _HID_LOCK();
  bool invert = device->gpio_invert;
  uint16_t keycode = device->keycode;
  bool debounced = device->gpio_debounce_ms != 0 && device->gpio_edge_ms != 0 &&
                   (now - device->gpio_edge_ms) < device->gpio_debounce_ms;
  if (!debounced) {
    device->gpio_edge_ms = now;
  }
  device->gpio_settling = true;
  hid_state_t rising_state = invert ? hid_state_off : hid_state_on;
  hid_state_t falling_state = invert ? hid_state_on : hid_state_off;
  if (!debounced && (event & (invert ? hw_gpio_falling : hw_gpio_rising)) != 0) {
    device->gpio_repeat_ms = now + device->gpio_repeat_delay_ms;
  }
  _HID_UNLOCK();

  if (debounced) {
    return;
  }

  if ((event & hw_gpio_rising) != 0) {
    hid_event_queue_keycode(device, rising_state, keycode);
  }
  if ((event & hw_gpio_falling) != 0) {
    hid_event_queue_keycode(device, falling_state, keycode);
  }
}

// From hid_poll(). Once an edge's bouncing is over, the pin's read, and if
// it's not as the last event left it, as the last edge was ignored, the press
// or release is sent now. A held button which repeats is pressed again, with
// hid_state_repeat, when it's due. With neither to do, the pin isn't read.
static bool _hid_gpio_device_read(hid_device_t *device, void *userdata) {
  (void)userdata;
  uint64_t now = sys_timestamp_ms();

  _HID_LOCK();
  bool settle = device->gpio_settling &&
                (now - device->gpio_edge_ms) >= device->gpio_debounce_ms;
  if (settle) {
    device->gpio_settling = false; // an edge from here on sets it again
  }
  bool invert = device->gpio_invert;
  uint16_t keycode = device->keycode;
  hw_gpio_t *gpio;
  memcpy(&gpio, device->context, sizeof(gpio));
  _HID_UNLOCK();

  bool queued = false;
  if (settle) {
    bool pressed = hw_gpio_get(gpio) != invert;
    _HID_LOCK();
    bool was = (device->state & hid_state_on) != 0;
    if (pressed && !was) {
      device->gpio_repeat_ms = now + device->gpio_repeat_delay_ms;
    }
    _HID_UNLOCK();
    if (pressed != was) {
      queued = hid_event_queue_keycode(device, pressed ? hid_state_on : hid_state_off,
                                       keycode);
      if (!queued) {
        // The event pool's full, so it's read again on the next poll
        _HID_LOCK();
        device->gpio_settling = true;
        _HID_UNLOCK();
      }
    }
  }

  _HID_LOCK();
  bool repeat = device->gpio_repeat_interval_ms != 0 && !device->gpio_settling &&
                (device->state & hid_state_on) != 0 && now >= device->gpio_repeat_ms;
  if (repeat) {
    device->gpio_repeat_ms = now + device->gpio_repeat_interval_ms;
  }
  _HID_UNLOCK();
  if (repeat &&
      hid_event_queue_keycode(device, hid_state_on | hid_state_repeat, keycode)) {
    queued = true;
  }
  return queued;
}

static bool _hid_gpio_device_deinit(hid_device_t *device, void *userdata) {
  (void)userdata; // the caller's own data now - see hid_device_userdata()

  hw_gpio_t *gpio;
  memcpy(&gpio, device->context, sizeof(gpio));
  hw_gpio_deinit(gpio); // its callback's stopped
  return true;
}

// Wrap an already-initialized gpio handle as a HID device, for
// hid_register_gpio() below and userbutton.c's hid_register_user_button(),
// which gets its handle from hw_gpio_init_userbutton().
hid_device_t *_hid_register_gpio(hid_t *instance, hw_gpio_t *gpio,
                                 uint16_t keycode, bool invert,
                                 const hid_gpio_config_t *config, void *userdata) {
  hid_gpio_config_t defaults = {0};
  if (config == NULL) {
    config = &defaults;
  }
  uint32_t id =
      ((uint32_t)hw_gpio_bank(gpio) << 16) | (uint32_t)hw_gpio_pin(gpio);
  hid_device_t *device = hid_register(instance, _hid_gpio_name, id,
                                      hid_type_gpio, config->hid_class, 0,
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
  device->gpio_debounce_ms = config->debounce_ms == 0                      ? HID_GPIO_DEBOUNCE_MS
                             : config->debounce_ms == HID_GPIO_DEBOUNCE_NONE ? 0
                                                                           : config->debounce_ms;
  // A lock key toggles once a press, so it doesn't repeat, as a keyboard's
  // doesn't
  bool lock = keycode == KEYCODE_CAPSLOCK || keycode == KEYCODE_NUMLOCK ||
              keycode == KEYCODE_SCROLLLOCK;
  device->gpio_repeat_interval_ms = lock ? 0 : config->repeat_interval_ms;
  device->gpio_repeat_delay_ms =
      config->repeat_delay_ms == 0 ? HID_GPIO_REPEAT_DELAY_MS : config->repeat_delay_ms;
  memcpy(device->context, &gpio, sizeof(gpio));
  _HID_UNLOCK();

  if (!hw_gpio_set_callback(gpio, _hid_gpio_callback, device)) {
    hid_deregister(instance, device); // which deinitializes the pin
    return NULL;
  }
  return device;
}

///////////////////////////////////////////////////////////////////////////////
// METHODS

hid_device_t *hid_register_gpio(hid_t *instance, uint8_t pin, uint16_t keycode,
                                const hid_gpio_config_t *config, void *userdata) {
  hid_gpio_config_t defaults = {0};
  if (config == NULL) {
    config = &defaults;
  }
  hw_gpio_mode_t mode = config->mode == hw_gpio_none ? hw_gpio_input : config->mode;
  if (mode != hw_gpio_input && mode != hw_gpio_pullup && mode != hw_gpio_pulldown) {
    return NULL;
  }
  hw_gpio_t *gpio = hw_gpio_init(config->bank, pin, mode);
  if (gpio == NULL) {
    sys_debugf("hid", "gpio register failed: bank=%u pin=%u mode=%u",
               (unsigned)config->bank, (unsigned)pin, (unsigned)mode);
    return NULL;
  }
  return _hid_register_gpio(instance, gpio, keycode, config->invert, config, userdata);
}

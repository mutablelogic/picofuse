#include "../../../hid/private.h"
#include <picofuse/dev/pimoroni/qwstpad.h>
#include <picofuse/dev/tca9555.h>
#include <picofuse/hid.h>
#include <picofuse/sys.h>
#include <string.h>

///////////////////////////////////////////////////////////////////////////////
// GLOBALS

// The defaults, when a config's are 0
#define QWSTPAD_INTERVAL_MS 10u
#define QWSTPAD_REPEAT_DELAY_MS 500u

// Its buttons, which connect their pins to ground, so they're inverted
#define QWSTPAD_BUTTONS                                                           \
  (DEV_QWSTPAD_UP | DEV_QWSTPAD_LEFT | DEV_QWSTPAD_RIGHT | DEV_QWSTPAD_DOWN |      \
   DEV_QWSTPAD_MINUS | DEV_QWSTPAD_PLUS | DEV_QWSTPAD_B | DEV_QWSTPAD_Y |           \
   DEV_QWSTPAD_A | DEV_QWSTPAD_X)

// Its LEDs' pins, LED 1 to 4, which light when they're low
static const uint8_t _qwstpad_leds[4] = {6, 7, 9, 10};

// Each button's key
static const struct {
  uint16_t button;
  uint16_t keycode;
} _qwstpad_keys[] = {
    {DEV_QWSTPAD_UP, KEYCODE_UP},       {DEV_QWSTPAD_DOWN, KEYCODE_DOWN},
    {DEV_QWSTPAD_LEFT, KEYCODE_LEFT},   {DEV_QWSTPAD_RIGHT, KEYCODE_RIGHT},
    {DEV_QWSTPAD_A, KEYCODE_A},         {DEV_QWSTPAD_B, KEYCODE_B},
    {DEV_QWSTPAD_X, KEYCODE_X},         {DEV_QWSTPAD_Y, KEYCODE_Y},
    {DEV_QWSTPAD_PLUS, KEYCODE_KPPLUS}, {DEV_QWSTPAD_MINUS, KEYCODE_KPMINUS},
};
#define QWSTPAD_KEYS (sizeof(_qwstpad_keys) / sizeof(_qwstpad_keys[0]))

///////////////////////////////////////////////////////////////////////////////
// TYPES

struct dev_qwstpad_t {
  dev_tca9555_t *tca9555;
};

// Overlaid onto hid_device_t.context, with the handle first, for
// hid_device_handle(). Only the poll uses it, once it's registered.
typedef struct {
  dev_qwstpad_t *pad;
  uint64_t repeat_ms;          // when the held button next repeats
  uint16_t held;               // the buttons reported held
  uint16_t repeating;          // the button which repeats, or 0
  uint16_t repeat_delay_ms;    // before it first repeats
  uint16_t repeat_interval_ms; // between repeats, or 0 for none
} _dev_qwstpad_hid_ctx_t;

_Static_assert(sizeof(_dev_qwstpad_hid_ctx_t) <= HID_DEVICE_CONTEXT_SIZE,
               "_dev_qwstpad_hid_ctx_t must fit in hid_device_t.context - see "
               "HID_DEVICE_CONTEXT_SIZE");

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

// The output levels for LEDs, as a bit each, from LED 1, which are lit low
static uint16_t _dev_qwstpad_led_levels(uint8_t leds) {
  uint16_t levels = 0;
  for (size_t i = 0; i < 4; i++) {
    if ((leds & (1u << i)) == 0) {
      levels |= (uint16_t)(1u << _qwstpad_leds[i]);
    }
  }
  return levels;
}

///////////////////////////////////////////////////////////////////////////////
// CALLBACKS

// Reads the buttons, and reports each which has changed. A button whose event
// can't be queued is tried again on the next poll. With a repeat interval,
// the button pressed last repeats while it's held.
static bool _dev_qwstpad_hid_read(hid_device_t *device, void *userdata) {
  (void)userdata;
  _dev_qwstpad_hid_ctx_t *ctx = (_dev_qwstpad_hid_ctx_t *)device->context;
  uint16_t buttons;
  if (!dev_qwstpad_buttons(ctx->pad, &buttons)) {
    return false;
  }
  uint64_t now = sys_timestamp_ms();

  bool queued = false;
  for (size_t i = 0; i < QWSTPAD_KEYS; i++) {
    uint16_t button = _qwstpad_keys[i].button;
    bool held = (buttons & button) != 0;
    if (held == ((ctx->held & button) != 0)) {
      continue;
    }
    if (!hid_event_queue_keycode(device, held ? hid_state_on : hid_state_off,
                                 _qwstpad_keys[i].keycode)) {
      continue;
    }
    queued = true;
    if (held) {
      ctx->held |= button;
      ctx->repeating = button;
      ctx->repeat_ms = now + ctx->repeat_delay_ms;
    } else {
      ctx->held &= (uint16_t)~button;
      if (ctx->repeating == button) {
        ctx->repeating = 0;
      }
    }
  }

  if (ctx->repeat_interval_ms != 0 && ctx->repeating != 0 && now >= ctx->repeat_ms) {
    for (size_t i = 0; i < QWSTPAD_KEYS; i++) {
      if (_qwstpad_keys[i].button == ctx->repeating) {
        if (hid_event_queue_keycode(device, hid_state_on | hid_state_repeat,
                                    _qwstpad_keys[i].keycode)) {
          queued = true;
        }
        break;
      }
    }
    ctx->repeat_ms = now + ctx->repeat_interval_ms;
  }
  return queued;
}

static const hid_device_callbacks_t _dev_qwstpad_hid_callbacks = {
    .read = _dev_qwstpad_hid_read,
};

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

dev_qwstpad_t *dev_qwstpad_init(hw_deviceio_t *device) {
  dev_tca9555_t *tca9555 = dev_tca9555_init(device);
  if (tca9555 == NULL) {
    return NULL;
  }
  dev_qwstpad_t *pad = sys_calloc(1, sizeof(*pad));
  if (pad == NULL ||
      !dev_tca9555_configure(tca9555, QWSTPAD_BUTTONS, QWSTPAD_BUTTONS,
                             _dev_qwstpad_led_levels(0))) {
    sys_free(pad);
    dev_tca9555_deinit(tca9555);
    return NULL;
  }
  pad->tca9555 = tca9555;
  return pad;
}

void dev_qwstpad_deinit(dev_qwstpad_t *pad) {
  if (pad == NULL) {
    return;
  }
  dev_qwstpad_set_leds(pad, 0);
  dev_tca9555_deinit(pad->tca9555);
  sys_free(pad);
}

///////////////////////////////////////////////////////////////////////////////
// METHODS

bool dev_qwstpad_buttons(dev_qwstpad_t *pad, uint16_t *buttons) {
  if (pad == NULL || buttons == NULL) {
    return false;
  }
  uint16_t value;
  if (!dev_tca9555_read(pad->tca9555, &value)) {
    return false;
  }
  *buttons = value & QWSTPAD_BUTTONS;
  return true;
}

bool dev_qwstpad_set_leds(dev_qwstpad_t *pad, uint8_t leds) {
  if (pad == NULL) {
    return false;
  }
  // Every LED's pin is high when none is lit, which is the mask
  return dev_tca9555_write(pad->tca9555, _dev_qwstpad_led_levels(0),
                           _dev_qwstpad_led_levels(leds));
}

hid_device_t *dev_qwstpad_register_hid(hid_t *instance, dev_qwstpad_t *pad,
                                       const dev_qwstpad_config_t *config,
                                       void *userdata) {
  if (pad == NULL) {
    return NULL;
  }
  dev_qwstpad_config_t defaults = {0};
  if (config == NULL) {
    config = &defaults;
  }

  // Registered without its callbacks, which are published once its context
  // is set, as a poll on another core could otherwise read it half set
  uint32_t interval_ms = config->interval_ms == 0 ? QWSTPAD_INTERVAL_MS : config->interval_ms;
  hid_device_t *device = hid_register(instance, "qwstpad", 0, hid_type_other,
                                      hid_class_joystick, interval_ms, userdata,
                                      (hid_device_callbacks_t){0});
  if (device == NULL) {
    return NULL;
  }
  _dev_qwstpad_hid_ctx_t *ctx = (_dev_qwstpad_hid_ctx_t *)device->context;
  memset(ctx, 0, sizeof(*ctx));
  ctx->pad = pad;
  ctx->repeat_interval_ms = config->repeat_interval_ms;
  ctx->repeat_delay_ms =
      config->repeat_delay_ms == 0 ? QWSTPAD_REPEAT_DELAY_MS : config->repeat_delay_ms;
  _HID_LOCK();
  device->callbacks = _dev_qwstpad_hid_callbacks;
  _HID_UNLOCK();
  return device;
}

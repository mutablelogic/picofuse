#include "../../hid/private.h"
#include "private.h"
#include <SDL3/SDL.h>
#include <picofuse/dev/sdl.h>
#include <picofuse/hid.h>
#include <stdatomic.h>

// SDL's keyboard, mouse and quit, as a HID device: keys as keycodes, the left
// mouse button as a touch, the mouse moving with it up as a hover, and
// quitting, such as by closing the last window, as a quit signal. Its events are read
// with the displays' (see _dev_sdl_pump()), so they're read whichever polls
// first, pix_poll() or hid_poll().

///////////////////////////////////////////////////////////////////////////////
// CONSTANTS

// How often hid_poll() reads SDL's events, when nothing else does
#define DEV_SDL_HID_POLLING_INTERVAL_MS 10u

///////////////////////////////////////////////////////////////////////////////
// GLOBALS

// The HID device, while there's one
static _Atomic(hid_device_t *) _dev_sdl_hid = NULL;

// A quit's been reported for the last window closing, so SDL's own, which
// follows it when there was only one, isn't
static bool _dev_sdl_quitting = false;

// SDL's scancodes, which are USB HID usages, as picofuse's keycodes
static const struct {
  SDL_Scancode scancode;
  uint16_t keycode;
} _dev_sdl_keys[] = {
    {SDL_SCANCODE_A, KEYCODE_A},
    {SDL_SCANCODE_B, KEYCODE_B},
    {SDL_SCANCODE_C, KEYCODE_C},
    {SDL_SCANCODE_D, KEYCODE_D},
    {SDL_SCANCODE_E, KEYCODE_E},
    {SDL_SCANCODE_F, KEYCODE_F},
    {SDL_SCANCODE_G, KEYCODE_G},
    {SDL_SCANCODE_H, KEYCODE_H},
    {SDL_SCANCODE_I, KEYCODE_I},
    {SDL_SCANCODE_J, KEYCODE_J},
    {SDL_SCANCODE_K, KEYCODE_K},
    {SDL_SCANCODE_L, KEYCODE_L},
    {SDL_SCANCODE_M, KEYCODE_M},
    {SDL_SCANCODE_N, KEYCODE_N},
    {SDL_SCANCODE_O, KEYCODE_O},
    {SDL_SCANCODE_P, KEYCODE_P},
    {SDL_SCANCODE_Q, KEYCODE_Q},
    {SDL_SCANCODE_R, KEYCODE_R},
    {SDL_SCANCODE_S, KEYCODE_S},
    {SDL_SCANCODE_T, KEYCODE_T},
    {SDL_SCANCODE_U, KEYCODE_U},
    {SDL_SCANCODE_V, KEYCODE_V},
    {SDL_SCANCODE_W, KEYCODE_W},
    {SDL_SCANCODE_X, KEYCODE_X},
    {SDL_SCANCODE_Y, KEYCODE_Y},
    {SDL_SCANCODE_Z, KEYCODE_Z},
    {SDL_SCANCODE_1, KEYCODE_1},
    {SDL_SCANCODE_2, KEYCODE_2},
    {SDL_SCANCODE_3, KEYCODE_3},
    {SDL_SCANCODE_4, KEYCODE_4},
    {SDL_SCANCODE_5, KEYCODE_5},
    {SDL_SCANCODE_6, KEYCODE_6},
    {SDL_SCANCODE_7, KEYCODE_7},
    {SDL_SCANCODE_8, KEYCODE_8},
    {SDL_SCANCODE_9, KEYCODE_9},
    {SDL_SCANCODE_0, KEYCODE_0},
    {SDL_SCANCODE_RETURN, KEYCODE_ENTER},
    {SDL_SCANCODE_ESCAPE, KEYCODE_ESC},
    {SDL_SCANCODE_BACKSPACE, KEYCODE_BACKSPACE},
    {SDL_SCANCODE_TAB, KEYCODE_TAB},
    {SDL_SCANCODE_SPACE, KEYCODE_SPACE},
    {SDL_SCANCODE_MINUS, KEYCODE_MINUS},
    {SDL_SCANCODE_EQUALS, KEYCODE_EQUAL},
    {SDL_SCANCODE_LEFTBRACKET, KEYCODE_LEFTBRACE},
    {SDL_SCANCODE_RIGHTBRACKET, KEYCODE_RIGHTBRACE},
    {SDL_SCANCODE_BACKSLASH, KEYCODE_BACKSLASH},
    {SDL_SCANCODE_SEMICOLON, KEYCODE_SEMICOLON},
    {SDL_SCANCODE_APOSTROPHE, KEYCODE_APOSTROPHE},
    {SDL_SCANCODE_GRAVE, KEYCODE_GRAVE},
    {SDL_SCANCODE_COMMA, KEYCODE_COMMA},
    {SDL_SCANCODE_PERIOD, KEYCODE_DOT},
    {SDL_SCANCODE_SLASH, KEYCODE_SLASH},
    {SDL_SCANCODE_CAPSLOCK, KEYCODE_CAPSLOCK},
    {SDL_SCANCODE_F1, KEYCODE_F1},
    {SDL_SCANCODE_F2, KEYCODE_F2},
    {SDL_SCANCODE_F3, KEYCODE_F3},
    {SDL_SCANCODE_F4, KEYCODE_F4},
    {SDL_SCANCODE_F5, KEYCODE_F5},
    {SDL_SCANCODE_F6, KEYCODE_F6},
    {SDL_SCANCODE_F7, KEYCODE_F7},
    {SDL_SCANCODE_F8, KEYCODE_F8},
    {SDL_SCANCODE_F9, KEYCODE_F9},
    {SDL_SCANCODE_F10, KEYCODE_F10},
    {SDL_SCANCODE_F11, KEYCODE_F11},
    {SDL_SCANCODE_F12, KEYCODE_F12},
    {SDL_SCANCODE_F13, KEYCODE_F13},
    {SDL_SCANCODE_F14, KEYCODE_F14},
    {SDL_SCANCODE_F15, KEYCODE_F15},
    {SDL_SCANCODE_F16, KEYCODE_F16},
    {SDL_SCANCODE_F17, KEYCODE_F17},
    {SDL_SCANCODE_F18, KEYCODE_F18},
    {SDL_SCANCODE_F19, KEYCODE_F19},
    {SDL_SCANCODE_F20, KEYCODE_F20},
    {SDL_SCANCODE_F21, KEYCODE_F21},
    {SDL_SCANCODE_F22, KEYCODE_F22},
    {SDL_SCANCODE_F23, KEYCODE_F23},
    {SDL_SCANCODE_F24, KEYCODE_F24},
    {SDL_SCANCODE_PRINTSCREEN, KEYCODE_SYSRQ},
    {SDL_SCANCODE_SCROLLLOCK, KEYCODE_SCROLLLOCK},
    {SDL_SCANCODE_INSERT, KEYCODE_INSERT},
    {SDL_SCANCODE_HOME, KEYCODE_HOME},
    {SDL_SCANCODE_PAGEUP, KEYCODE_PAGEUP},
    {SDL_SCANCODE_DELETE, KEYCODE_DELETE},
    {SDL_SCANCODE_END, KEYCODE_END},
    {SDL_SCANCODE_PAGEDOWN, KEYCODE_PAGEDOWN},
    {SDL_SCANCODE_RIGHT, KEYCODE_RIGHT},
    {SDL_SCANCODE_LEFT, KEYCODE_LEFT},
    {SDL_SCANCODE_DOWN, KEYCODE_DOWN},
    {SDL_SCANCODE_UP, KEYCODE_UP},
    {SDL_SCANCODE_NUMLOCKCLEAR, KEYCODE_NUMLOCK},
    {SDL_SCANCODE_KP_DIVIDE, KEYCODE_KPSLASH},
    {SDL_SCANCODE_KP_MULTIPLY, KEYCODE_KPASTERISK},
    {SDL_SCANCODE_KP_MINUS, KEYCODE_KPMINUS},
    {SDL_SCANCODE_KP_PLUS, KEYCODE_KPPLUS},
    {SDL_SCANCODE_KP_ENTER, KEYCODE_KPENTER},
    {SDL_SCANCODE_KP_1, KEYCODE_KP1},
    {SDL_SCANCODE_KP_2, KEYCODE_KP2},
    {SDL_SCANCODE_KP_3, KEYCODE_KP3},
    {SDL_SCANCODE_KP_4, KEYCODE_KP4},
    {SDL_SCANCODE_KP_5, KEYCODE_KP5},
    {SDL_SCANCODE_KP_6, KEYCODE_KP6},
    {SDL_SCANCODE_KP_7, KEYCODE_KP7},
    {SDL_SCANCODE_KP_8, KEYCODE_KP8},
    {SDL_SCANCODE_KP_9, KEYCODE_KP9},
    {SDL_SCANCODE_KP_0, KEYCODE_KP0},
    {SDL_SCANCODE_KP_PERIOD, KEYCODE_KPDOT},
    {SDL_SCANCODE_KP_EQUALS, KEYCODE_KPEQUAL},
    {SDL_SCANCODE_MUTE, KEYCODE_MUTE},
    {SDL_SCANCODE_VOLUMEUP, KEYCODE_VOLUMEUP},
    {SDL_SCANCODE_VOLUMEDOWN, KEYCODE_VOLUMEDOWN},
    {SDL_SCANCODE_LCTRL, KEYCODE_LEFTCTRL},
    {SDL_SCANCODE_LSHIFT, KEYCODE_LEFTSHIFT},
    {SDL_SCANCODE_LALT, KEYCODE_LEFTALT},
    {SDL_SCANCODE_LGUI, KEYCODE_LEFTMETA},
    {SDL_SCANCODE_RCTRL, KEYCODE_RIGHTCTRL},
    {SDL_SCANCODE_RSHIFT, KEYCODE_RIGHTSHIFT},
    {SDL_SCANCODE_RALT, KEYCODE_RIGHTALT},
    {SDL_SCANCODE_RGUI, KEYCODE_RIGHTMETA},
};

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

// A scancode's keycode, or KEYCODE_NONE if it has none
static uint16_t _dev_sdl_keycode(SDL_Scancode scancode) {
  for (size_t i = 0; i < sizeof(_dev_sdl_keys) / sizeof(_dev_sdl_keys[0]); i++) {
    if (_dev_sdl_keys[i].scancode == scancode) {
      return _dev_sdl_keys[i].keycode;
    }
  }
  return KEYCODE_NONE;
}

// A point in a window, as a touch's: SDL's are fractions of a pixel, which are
// left out
static pix_point_t _dev_sdl_point(float x, float y) {
  return (pix_point_t){.x = (int16_t)x, .y = (int16_t)y};
}

// Whether a key toggles a lock, which a repeat mustn't toggle again
static bool _dev_sdl_lock_key(uint16_t keycode) {
  return keycode == KEYCODE_CAPSLOCK || keycode == KEYCODE_NUMLOCK ||
         keycode == KEYCODE_SCROLLLOCK;
}

bool _dev_sdl_hid_active(void) { return atomic_load(&_dev_sdl_hid) != NULL; }

bool _dev_sdl_hid_quit(void) {
  hid_device_t *device = atomic_load(&_dev_sdl_hid);
  if (device == NULL) {
    return true;
  }
  if (!hid_event_queue_signal(device, sys_env_signal_quit)) {
    return false;
  }
  _dev_sdl_quitting = true;
  return true;
}

void _dev_sdl_hid_shown(void) { _dev_sdl_quitting = false; }

// A key pressed, held, or released, the left mouse button pressed, moved or
// released, or quitting, as the device's event, or false if it couldn't be
// queued. Other events, such as the other buttons, aren't reported.
bool _dev_sdl_hid_event(const SDL_Event *event) {
  hid_device_t *device = atomic_load(&_dev_sdl_hid);
  if (device == NULL) {
    return true;
  }
  switch (event->type) {
  case SDL_EVENT_KEY_DOWN:
  case SDL_EVENT_KEY_UP: {
    uint16_t keycode = _dev_sdl_keycode(event->key.scancode);
    if (keycode == KEYCODE_NONE || (event->key.repeat && _dev_sdl_lock_key(keycode))) {
      return true;
    }
    hid_state_t state = event->type == SDL_EVENT_KEY_DOWN ? hid_state_on : hid_state_off;
    if (event->key.repeat) {
      state |= hid_state_repeat;
    }
    return hid_event_queue_keycode(device, state, keycode);
  }
  case SDL_EVENT_MOUSE_BUTTON_DOWN:
  case SDL_EVENT_MOUSE_BUTTON_UP:
    if (event->button.button != SDL_BUTTON_LEFT) {
      return true;
    }
    return hid_event_queue_touch(device,
                                 event->type == SDL_EVENT_MOUSE_BUTTON_DOWN ? hid_state_on
                                                                            : hid_state_off,
                                 _dev_sdl_point(event->button.x, event->button.y), 0, 0);
  case SDL_EVENT_MOUSE_MOTION:
    return hid_event_queue_touch(
        device, (event->motion.state & SDL_BUTTON_LMASK) != 0 ? hid_state_repeat : hid_state_hover,
        _dev_sdl_point(event->motion.x, event->motion.y), 0, 0);
  case SDL_EVENT_QUIT:
    // Reported already, if it's for closing the last window
    if (_dev_sdl_quitting) {
      _dev_sdl_quitting = false;
      return true;
    }
    return hid_event_queue_signal(device, sys_env_signal_quit);
  default:
    return true;
  }
}

static bool _dev_sdl_hid_read(hid_device_t *device, void *userdata) {
  (void)device;
  (void)userdata;
  _dev_sdl_pump();
  return true;
}

static bool _dev_sdl_hid_deinit(hid_device_t *device, void *userdata) {
  (void)userdata;
  hid_device_t *expected = device;
  atomic_compare_exchange_strong(&_dev_sdl_hid, &expected, NULL);
  return true;
}

// Read on the main worker, as SDL's events are only pumped on the main thread on macOS
static const hid_device_callbacks_t _dev_sdl_hid_callbacks = {
    .read = _dev_sdl_hid_read,
    .deinit = _dev_sdl_hid_deinit,
    .main = true,
};

///////////////////////////////////////////////////////////////////////////////
// METHODS

hid_device_t *dev_sdl_register_hid(hid_t *instance, void *userdata) {
  hid_device_t *none = NULL;
  hid_device_t *device =
      hid_register(instance, "sdl", 0, hid_type_other, hid_class_keyboard,
                   DEV_SDL_HID_POLLING_INTERVAL_MS, userdata, _dev_sdl_hid_callbacks);
  if (device == NULL) {
    return NULL;
  }
  if (!atomic_compare_exchange_strong(&_dev_sdl_hid, &none, device)) {
    hid_deregister(instance, device); // there's one already
    return NULL;
  }
  return device;
}

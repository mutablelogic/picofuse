#include <SDL3/SDL.h>
#include <picofuse/dev/sdl.h>
#include <picofuse/hid.h>
#include <picofuse/pix.h>
#include <picofuse/sys.h>
#include <test/pix.h>
#include <test/test.h>

// dev_sdl_register_hid(): SDL's events, pushed onto its queue as if they'd
// come from a hidden window, as HID events - Shift and A, A repeating, the
// left mouse button pressed, dragged and released, moving without it, a hover, and
// quitting. Then more keys than HID has room for at once, which all arrive,
// Caps Lock held, which toggles once, and windows closed, which quit once the
// display's is. Skips without a display to open a window on.

#define EVENTS 64
#define FLOOD 40

static hid_event_t *_events[EVENTS];
static int _count = 0;

static void _push(SDL_Event event) {
  test_assert(SDL_PushEvent(&event));
}

static void _key(Uint32 type, SDL_Scancode scancode, bool repeat) {
  SDL_Event event = {.type = type};
  event.key.scancode = scancode;
  event.key.down = type == SDL_EVENT_KEY_DOWN;
  event.key.repeat = repeat;
  _push(event);
}

static void _button(Uint32 type, Uint8 button, float x, float y) {
  SDL_Event event = {.type = type};
  event.button.button = button;
  event.button.down = type == SDL_EVENT_MOUSE_BUTTON_DOWN;
  event.button.x = x;
  event.button.y = y;
  _push(event);
}

static void _motion(SDL_MouseButtonFlags state, float x, float y) {
  SDL_Event event = {.type = SDL_EVENT_MOUSE_MOTION};
  event.motion.state = state;
  event.motion.x = x;
  event.motion.y = y;
  _push(event);
}

static hid_keycode_t _keycode(int i) {
  test_assert(i < _count && _events[i]->type == hid_event_type_keycode);
  return _events[i]->data.keycode;
}

// Polls, and takes what HID queued, until there are as many as expected, or
// a second has passed
static void _collect(hid_t *hid, sys_event_queue_t *queue, int expected) {
  uint64_t start = sys_timestamp_ms();
  while (_count < expected && sys_timestamp_ms() - start < 1000) {
    hid_poll(hid);
    test_pix_poll();
    sys_event_t event;
    while (_count < EVENTS && (event = sys_event_queue_try_pop(queue)) != NULL) {
      test_assert(hid_event_owned(hid, event));
      hid_event_type_t type = ((hid_event_t *)event)->type;
      if (type == hid_event_type_keycode || type == hid_event_type_touch ||
          type == hid_event_type_signal) {
        _events[_count++] = event;
      } else {
        hid_event_free(event);
      }
    }
    sys_sleep_ms(5);
  }
}

static void _free_events(void) {
  for (int i = 0; i < _count; i++) {
    hid_event_free(_events[i]);
  }
  _count = 0;
}

static void _close(SDL_WindowID window_id) {
  SDL_Event event = {.type = SDL_EVENT_WINDOW_CLOSE_REQUESTED};
  event.window.windowID = window_id;
  _push(event);
}

static hid_touch_t _touch(int i) {
  test_assert(i < _count && _events[i]->type == hid_event_type_touch);
  return _events[i]->data.touch;
}

test_main_hw(0) {
  sys_event_queue_t *queue = sys_event_queue_init(EVENTS);
  hid_t *hid = hid_init(queue);
  test_assert(queue != NULL && hid != NULL);
  int marker = 0;
  hid_device_t *device = dev_sdl_register_hid(hid, &marker);
  test_assert(device != NULL && hid_device_userdata(device) == &marker);
  test_assert(dev_sdl_register_hid(hid, NULL) == NULL); // one at once

  // SDL starts with a display
  pix_display_t *display = dev_sdl_init("dev_sdl_hid", (pix_size_t){.w = 32, .h = 32},
                                        PIX_FMT_RGB888, dev_sdl_hidden);
  if (display == NULL) {
    sys_printf("[dev_sdl_hid] no display to open a window on, skipping\n");
    hid_deinit(hid);
    sys_event_queue_deinit(queue);
    return;
  }
  SDL_PumpEvents();
  SDL_FlushEvents(SDL_EVENT_FIRST, SDL_EVENT_LAST); // the window's own

  _key(SDL_EVENT_KEY_DOWN, SDL_SCANCODE_LSHIFT, false);
  _key(SDL_EVENT_KEY_DOWN, SDL_SCANCODE_A, false);
  _key(SDL_EVENT_KEY_DOWN, SDL_SCANCODE_A, true);
  _key(SDL_EVENT_KEY_UP, SDL_SCANCODE_A, false);
  _key(SDL_EVENT_KEY_UP, SDL_SCANCODE_LSHIFT, false);
  _key(SDL_EVENT_KEY_DOWN, SDL_SCANCODE_UNKNOWN, false); // no keycode, so nothing
  _button(SDL_EVENT_MOUSE_BUTTON_DOWN, SDL_BUTTON_LEFT, 10, 12);
  _motion(SDL_BUTTON_LMASK, 11, 13);
  _button(SDL_EVENT_MOUSE_BUTTON_UP, SDL_BUTTON_LEFT, 11, 13);
  _motion(0, 20, 20);                                  // no button, so a hover
  _button(SDL_EVENT_MOUSE_BUTTON_DOWN, SDL_BUTTON_RIGHT, 1, 1); // nor the right
  SDL_Event quit = {.type = SDL_EVENT_QUIT};
  _push(quit);

  // Read when HID polls it, or the display does
  _collect(hid, queue, 10);
  sys_printf("[dev_sdl_hid] %d events\n", _count);
  test_assert(_count == 10);

  // Shift, then A with Shift held, repeating, and both released
  test_assert(_keycode(0).keycode == KEYCODE_LEFTSHIFT && (_keycode(0).state & hid_state_on));
  test_assert(_keycode(1).keycode == KEYCODE_A && (_keycode(1).state & hid_state_on));
  test_assert((_keycode(1).state & hid_state_left_shift) != 0);
  test_assert((_keycode(1).state & hid_state_repeat) == 0);
  test_assert(_keycode(2).keycode == KEYCODE_A && (_keycode(2).state & hid_state_repeat));
  test_assert(_keycode(3).keycode == KEYCODE_A && (_keycode(3).state & hid_state_off));
  test_assert(_keycode(4).keycode == KEYCODE_LEFTSHIFT && (_keycode(4).state & hid_state_off));
  test_assert((_keycode(4).state & hid_state_left_shift) == 0);

  // A touch, moved, and lifted
  test_assert((_touch(5).state & hid_state_on) && _touch(5).slot == 0);
  test_assert(_touch(5).point.x == 10 && _touch(5).point.y == 12);
  test_assert((_touch(6).state & hid_state_repeat) != 0);
  test_assert(_touch(6).point.x == 11 && _touch(6).point.y == 13);
  test_assert((_touch(7).state & hid_state_off) != 0);

  // Moved with nothing pressed, a hover
  test_assert(_touch(8).state == hid_state_hover);
  test_assert(_touch(8).point.x == 20 && _touch(8).point.y == 20);

  // Quitting
  test_assert(_events[9]->type == hid_event_type_signal);
  test_assert(_events[9]->data.signal.signal == sys_env_signal_quit);
  test_assert(_events[9]->device == device);

  _free_events();

  // More keys than HID has events for at once: those it has no room for wait in
  // SDL's queue, and all of them arrive, in order, as the first are freed
  for (int i = 0; i < FLOOD / 2; i++) {
    _key(SDL_EVENT_KEY_DOWN, SDL_SCANCODE_B, false);
    _key(SDL_EVENT_KEY_UP, SDL_SCANCODE_B, false);
  }
  int received = 0;
  uint64_t start = sys_timestamp_ms();
  while (received < FLOOD && sys_timestamp_ms() - start < 2000) {
    _collect(hid, queue, 1);
    for (int i = 0; i < _count; i++) {
      test_assert(_keycode(i).keycode == KEYCODE_B);
      test_assert((_keycode(i).state & (received % 2 == 0 ? hid_state_on : hid_state_off)) != 0);
      received++;
    }
    _free_events();
  }
  sys_printf("[dev_sdl_hid] %d of %d keys\n", received, FLOOD);
  test_assert(received == FLOOD);

  // Caps Lock held toggles it once, however often it repeats
  _key(SDL_EVENT_KEY_DOWN, SDL_SCANCODE_CAPSLOCK, false);
  _key(SDL_EVENT_KEY_DOWN, SDL_SCANCODE_CAPSLOCK, true);
  _key(SDL_EVENT_KEY_DOWN, SDL_SCANCODE_CAPSLOCK, true);
  _key(SDL_EVENT_KEY_UP, SDL_SCANCODE_CAPSLOCK, false);
  _key(SDL_EVENT_KEY_DOWN, SDL_SCANCODE_A, false);
  _collect(hid, queue, 3);
  test_assert(_count == 3);
  test_assert(_keycode(0).keycode == KEYCODE_CAPSLOCK && (_keycode(0).state & hid_state_on));
  test_assert(_keycode(1).keycode == KEYCODE_CAPSLOCK && (_keycode(1).state & hid_state_off));
  test_assert(_keycode(2).keycode == KEYCODE_A && (_keycode(2).state & hid_state_caps_lock));
  _free_events();

  // Two windows, the display's shown and another of SDL's own: closing the other
  // only hides it, while the display's is shown, and closing the display's is a
  // quit, and SDL's own quit after it isn't another. (pix has one display by
  // default, so the other isn't one.)
  SDL_Window *other = SDL_CreateWindow("other", 16, 16, SDL_WINDOW_HIDDEN);
  test_assert(other != NULL);
  SDL_WindowID ours = 0;
  for (SDL_WindowID id = 1; id < 16 && ours == 0; id++) {
    SDL_Window *window = SDL_GetWindowFromID(id);
    if (window != NULL && window != other) {
      ours = id;
    }
  }
  test_assert(ours != 0);
  SDL_ShowWindow(SDL_GetWindowFromID(ours));
  SDL_PumpEvents();
  _collect(hid, queue, 0);
  _free_events();
  _close(SDL_GetWindowID(other));
  _collect(hid, queue, 1);
  test_assert(_count == 0);
  test_assert((SDL_GetWindowFlags(SDL_GetWindowFromID(ours)) & SDL_WINDOW_HIDDEN) == 0);
  _close(ours);
  _push(quit);
  _collect(hid, queue, 2);
  test_assert(_count == 1 && _events[0]->type == hid_event_type_signal);
  test_assert(_events[0]->data.signal.signal == sys_env_signal_quit);
  test_assert((SDL_GetWindowFlags(SDL_GetWindowFromID(ours)) & SDL_WINDOW_HIDDEN) != 0);
  _free_events();
  SDL_DestroyWindow(other);

  pix_display_deinit(display);
  hid_deinit(hid);
  sys_event_queue_deinit(queue);
}

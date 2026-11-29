#define SDL_MAIN_HANDLED // so SDL doesn't rename main
#include <SDL.h>
#include <picofuse/dev/sdl.h>
#include <picofuse/hid.h>
#include <picofuse/pix.h>
#include <picofuse/sys.h>
#include <test/test.h>

// dev_sdl_register_hid(): SDL's events, pushed onto its queue as if they'd
// come from a hidden window, as HID events - Shift and A, A repeating, the
// left mouse button pressed, dragged and released, moving without it, and
// quitting. Skips without a display to open a window on.

#define EVENTS 16

static hid_event_t *_events[EVENTS];
static int _count = 0;

static void _push(SDL_Event event) {
  test_assert(SDL_PushEvent(&event) == 1);
}

static void _key(Uint32 type, SDL_Scancode scancode, Uint8 repeat) {
  SDL_Event event = {.type = type};
  event.key.keysym.scancode = scancode;
  event.key.repeat = repeat;
  _push(event);
}

static void _button(Uint32 type, Uint8 button, Sint32 x, Sint32 y) {
  SDL_Event event = {.type = type};
  event.button.button = button;
  event.button.x = x;
  event.button.y = y;
  _push(event);
}

static void _motion(Uint32 state, Sint32 x, Sint32 y) {
  SDL_Event event = {.type = SDL_MOUSEMOTION};
  event.motion.state = state;
  event.motion.x = x;
  event.motion.y = y;
  _push(event);
}

static hid_keycode_t _keycode(int i) {
  test_assert(i < _count && _events[i]->type == hid_event_type_keycode);
  return _events[i]->data.keycode;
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
  SDL_FlushEvents(SDL_FIRSTEVENT, SDL_LASTEVENT); // the window's own

  _key(SDL_KEYDOWN, SDL_SCANCODE_LSHIFT, 0);
  _key(SDL_KEYDOWN, SDL_SCANCODE_A, 0);
  _key(SDL_KEYDOWN, SDL_SCANCODE_A, 1);
  _key(SDL_KEYUP, SDL_SCANCODE_A, 0);
  _key(SDL_KEYUP, SDL_SCANCODE_LSHIFT, 0);
  _key(SDL_KEYDOWN, SDL_SCANCODE_UNKNOWN, 0); // no keycode, so nothing
  _button(SDL_MOUSEBUTTONDOWN, SDL_BUTTON_LEFT, 10, 12);
  _motion(SDL_BUTTON_LMASK, 11, 13);
  _button(SDL_MOUSEBUTTONUP, SDL_BUTTON_LEFT, 11, 13);
  _motion(0, 20, 20);                                  // no button, so nothing
  _button(SDL_MOUSEBUTTONDOWN, SDL_BUTTON_RIGHT, 1, 1); // nor the right
  SDL_Event quit = {.type = SDL_QUIT};
  _push(quit);

  // Read when HID polls it, or the display does
  uint64_t start = sys_timestamp_ms();
  while (_count < 9 && sys_timestamp_ms() - start < 1000) {
    hid_poll(hid);
    pix_poll();
    sys_event_t event;
    while (_count < EVENTS && (event = sys_event_queue_try_pop(queue)) != NULL) {
      test_assert(hid_event_owned(hid, event));
      if (((hid_event_t *)event)->type == hid_event_type_keycode ||
          ((hid_event_t *)event)->type == hid_event_type_touch ||
          ((hid_event_t *)event)->type == hid_event_type_signal) {
        _events[_count++] = event;
      } else {
        hid_event_free(event);
      }
    }
    sys_sleep_ms(5);
  }
  sys_printf("[dev_sdl_hid] %d events\n", _count);
  test_assert(_count == 9);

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

  // Quitting
  test_assert(_events[8]->type == hid_event_type_signal);
  test_assert(_events[8]->data.signal.signal == sys_env_signal_quit);
  test_assert(_events[8]->device == device);

  for (int i = 0; i < _count; i++) {
    hid_event_free(_events[i]);
  }
  pix_display_deinit(display);
  hid_deinit(hid);
  sys_event_queue_deinit(queue);
}

#pragma once
#include <SDL3/SDL.h>

// Reads SDL's events, for the displays and the HID device, if SDL is started.
// See sdl.c.
void _dev_sdl_pump(void);

// Hands an event which isn't a display's to the HID device, if there's one,
// and returns false if it couldn't be queued, so it's kept. See hid.c.
bool _dev_sdl_hid_event(const SDL_Event *event);

// Whether there's a HID device, which closing a window is reported to
bool _dev_sdl_hid_active(void);

// Queues a quit, once every window's closed, and returns false if it couldn't
// be. SDL's own quit, which follows when there was only one, isn't reported.
bool _dev_sdl_hid_quit(void);

// A window's shown again, so SDL's next quit is reported
void _dev_sdl_hid_shown(void);

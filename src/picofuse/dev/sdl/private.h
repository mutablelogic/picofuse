#pragma once
#include <SDL.h>

// Reads SDL's events, for the displays and the HID device, if SDL is started.
// See sdl.c.
void _dev_sdl_pump(void);

// Hands an event which isn't a display's to the HID device, if there's one.
// See hid.c.
void _dev_sdl_hid_event(const SDL_Event *event);

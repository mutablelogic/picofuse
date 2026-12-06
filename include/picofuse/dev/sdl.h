/**
 * @file sdl.h
 * @brief SDL display interface.
 * @defgroup SDL SDL
 * @ingroup Display
 *
 * This module provides a device-level API for SDL-based displays, in windows,
 * and their keyboard, mouse and quitting as a HID device (see
 * dev_sdl_register_hid()). Their events are read on the thread which polls
 * them, which on a Mac has to be the program's first.
 */
#pragma once

#include <picofuse/hid.h>
#include <picofuse/pix.h>

///////////////////////////////////////////////////////////////////////////////
// TYPES

/**
 * @brief Flags for SDL display creation.
 * @ingroup SDL
 */
typedef enum {
  dev_sdl_none = 0,             ///< No flags.
  dev_sdl_fullscreen = 1 << 0,  ///< Open the window fullscreen.
  dev_sdl_borderless = 1 << 1,  ///< Create the window without a title bar
                                ///< or borders.
  dev_sdl_centered = 1 << 2,    ///< Center the window - the default
                                ///< position is otherwise platform-defined.
  dev_sdl_hidden = 1 << 3,      ///< Create the window without showing it -
                                ///< for exercising this backend headlessly
                                ///< (CI, no display server) with a real
                                ///< window/event loop behind it.
} dev_sdl_flags_t;

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

/** @name Lifecycle
 * @{ */

/**
 * @brief Initialize an SDL-backed display.
 * @ingroup SDL
 * @param title The window title. `NULL` falls back to the program's own
 * name.
 * @param size The display size, in pixels.
 * @param format The pixel format the display's bitmap should use.
 * @param flags Window creation flags - see @ref dev_sdl_flags_t.
 * @return A display handle bound to a real SDL window, or `NULL` on
 * failure (SDL3 unavailable on this build, an unsupported @p format, or
 * the underlying `SDL_CreateWindow()`/`SDL_CreateRenderer()`/
 * `SDL_CreateTexture()` call failing). It's redrawn when it's changed, as
 * often as pix_display_set_interval() allows.
 */
pix_display_t *dev_sdl_init(const char *title, pix_size_t size,
                            pix_format_t format, dev_sdl_flags_t flags);

/** @} */

///////////////////////////////////////////////////////////////////////////////
// HID

/** @name HID
 * @{ */

/**
 * @brief Register SDL's keyboard, mouse and quitting as a HID device.
 * @ingroup SDL
 * @param instance HID instance, which owns the device from then on.
 * @param userdata Opaque user data, retrievable via hid_device_userdata().
 * @return The device, or `NULL` if there's one already, or there's no SDL on
 * this build.
 *
 * Its events come once a display has started SDL (see dev_sdl_init()), from
 * whichever window has the focus:
 *
 * - A key pressed or released is a keycode event with `hid_state_on` or
 *   `hid_state_off`, and a held key repeating adds `hid_state_repeat`, with
 *   Shift and the other modifiers in its state.
 * - The left mouse button is a touch, in slot 0, at the pointer's place in the
 *   window, as on a touchscreen: pressed is `hid_state_on`, moved while it's
 *   pressed `hid_state_repeat`, and released `hid_state_off`. The mouse moving
 *   while it's not pressed is `hid_state_hover`.
 * - Quitting, by closing the last window, or with Cmd-Q on a Mac, is a signal
 *   event of `sys_env_signal_quit`.
 *
 * It's polled every 10 ms, and its events are read with the displays' too, so
 * pix_poll() and hid_poll() have to be called from the same thread, the one
 * SDL was started on - in a run loop, the main worker, where pix_poll() polls
 * SDL's displays and their draws are posted.
 */
hid_device_t *dev_sdl_register_hid(hid_t *instance, void *userdata);

/** @} */


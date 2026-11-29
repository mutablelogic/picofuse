/**
 * @file drm.h
 * @brief Linux DRM/KMS display interface.
 * @defgroup DRM DRM
 * @ingroup Display
 *
 * A display on Linux's DRM/KMS, such as a Raspberry Pi's DSI touch display,
 * without a window system: the GPU scans the frame out of memory, and a new
 * frame is shown at the display's next refresh.
 *
 * The display is drawn into a bitmap in ordinary memory, @ref PIX_FMT_XRGB8888,
 * which keeps what's drawn from one redraw to the next. Each redraw copies the
 * area which changed into the one of two buffers which isn't on screen, and
 * flips to it when the display next refreshes, so it never tears. It's only
 * redrawn when it's changed (see pix_display_invalidate()), and once the last
 * flip has finished, so at most once a refresh.
 *
 * Opening the device needs read and write access to it, which a member of the
 * video group has, and nothing else, such as a window system, using the
 * display. What was on screen, such as the console, is shown again when the
 * display is deinitialized.
 */
#pragma once

#include <picofuse/pix.h>

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

/** @name Lifecycle
 * @{ */

/**
 * @brief Initialize a display on a DRM device.
 * @ingroup DRM
 * @param device The device, or `NULL` for "/dev/dri/card0".
 * @param rotation Degrees the picture's turned clockwise on the screen - 0, 90,
 * 180 or 270 - such as for a screen which is mounted upside down. 90 and 270
 * swap its width and height. A touchscreen on it has a rotation of its own,
 * with hid_register_evdev()'s config, which needn't be the same, as its axes
 * may run its own way: a Raspberry Pi's DSI display needs no rotation, but its
 * touchscreen's points are turned 180 from its picture's.
 * @return A display handle for the device's first connected display, at its
 * preferred mode, whose size, turned, is the bitmap's in a draw callback.
 * `NULL` if there's none, it can't be opened or used, the rotation's another,
 * or it isn't Linux.
 */
pix_display_t *dev_drm_init(const char *device, uint16_t rotation);

/** @} */

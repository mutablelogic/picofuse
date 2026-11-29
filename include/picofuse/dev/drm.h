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
 * @return A display handle for the device's first connected display, at its
 * preferred mode, whose size is the bitmap's in a draw callback. `NULL` if
 * there's none, it can't be opened or used, or it isn't Linux.
 */
pix_display_t *dev_drm_init(const char *device);

/** @} */

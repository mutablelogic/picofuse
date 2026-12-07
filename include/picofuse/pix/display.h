/**
 * @file display.h
 * @brief Opaque display handle.
 * @defgroup PixelDisplay Display
 * @ingroup Pixel
 *
 * Displays can be created by a backend, which returns a pix_display_t
 * handle. The backends are:
 *
 * - SDL: `dev_sdl_init()`
 * - Linux DRM/KMS: `dev_drm_init()`
 * - ILI9341, over SPI: `dev_ili9341_display()`
 * - ST7789, over SPI: `dev_st7789_display()`
 * - UC8151 e-ink, over SPI: `dev_uc8151_display()`
 * - Pimoroni Presto, ST7701 over parallel RGB: `dev_presto_display()`
 *
 * A display is usually backed by a bitmap buffer of a specific pixel
 * format, but how that's implemented is up to the backend.
 */
#pragma once
#include "bitmap.h"
#include <picofuse/sys/event.h>
#include <stdbool.h>

/**
 * @brief Opaque display descriptor.
 * @ingroup PixelDisplay
 */
typedef struct pix_display_t pix_display_t;

/**
 * @brief Maximum number of concurrently active displays.
 * @ingroup PixelDisplay
 *
 * Displays come from a small fixed-size pool, not the heap. Override by
 * defining `PIX_DISPLAY_POOL_CAPACITY` at compile time.
 */
#ifndef PIX_DISPLAY_POOL_CAPACITY
#define PIX_DISPLAY_POOL_CAPACITY 1u
#endif

/**
 * @brief Size in bytes of backend-private state embedded in each display.
 * @ingroup PixelDisplay
 *
 * Default fits the SDL backend's context, the largest today. Must be
 * defined identically everywhere `pix_display_t` is used - override by
 * defining `PIX_DISPLAY_CONTEXT_SIZE` globally at compile time.
 */
#ifndef PIX_DISPLAY_CONTEXT_SIZE
#define PIX_DISPLAY_CONTEXT_SIZE 64u
#endif

/**
 * @brief Draw callback signature.
 * @ingroup PixelDisplay
 * @param display The display being drawn.
 * @param bitmap The display's bitmap, already locked for direct pixel
 * access - the callback should draw into it, but never lock/unlock it
 * itself.
 * @param userdata Opaque pointer, as passed to `pix_display_set_callback()`.
 *
 * Called by pix_draw(), on whichever worker takes the display's draw event,
 * one draw at a time for each display - never called directly. A display
 * whose backend is the main worker's, such as SDL's, is drawn there.
 */
typedef void (*pix_display_draw_t)(pix_display_t *display, pix_bitmap_t *bitmap,
                                   void *userdata);

///////////////////////////////////////////////////////////////////////////////
// METHODS

/** @name Methods
 * @{ */

/**
 * @brief Register the function that draws this display's contents.
 * @ingroup PixelDisplay
 * @param display The display to set the callback on. A no-op if invalid.
 * @param callback Called whenever @p display is due a redraw, or `NULL` to
 * clear a previously registered callback.
 * @param userdata Opaque pointer passed back to @p callback unchanged.
 */
void pix_display_set_callback(pix_display_t *display,
                              pix_display_draw_t callback, void *userdata);

/**
 * @brief Set the shortest time between this display's redraws.
 * @ingroup PixelDisplay
 * @param display The display. A no-op if invalid.
 * @param interval_ms The fewest milliseconds from one redraw to the next, or
 * `0` to redraw as soon as it's changed and its backend is ready, which is
 * the default. A display is only redrawn when it's changed - see
 * pix_display_invalidate().
 */
void pix_display_set_interval(pix_display_t *display, uint32_t interval_ms);

/**
 * @brief Mark an area of a display as changed, so it's redrawn.
 * @ingroup PixelDisplay
 * @param display The display. A no-op if invalid.
 * @param origin The area's top-left corner.
 * @param size The area's size. The area is clipped to the display, and one
 * which is empty, or wholly outside it, changes nothing.
 *
 * The areas marked since the last redraw are combined into one rectangle
 * which covers them all, which pix_display_dirty() returns, and the display
 * is redrawn, by pix_draw(), once its interval has passed and its backend
 * is ready: its draw's posted at once if it is, and otherwise when its
 * backend says it's ready, or by pix_poll(), which posts a main worker's
 * display, such as SDL's. Safe to call from any thread,
 * including from a draw callback, when the area's drawn once that draw's done.
 */
void pix_display_invalidate(pix_display_t *display, pix_point_t origin,
                            pix_size_t size);

/**
 * @brief Mark the whole of a display as changed, so it's redrawn.
 * @ingroup PixelDisplay
 * @param display The display. A no-op if invalid.
 *
 * A new display starts like this, so it's drawn as soon as it has a draw
 * callback.
 */
void pix_display_invalidate_all(pix_display_t *display);

/**
 * @brief Return the area of a display which has changed.
 * @ingroup PixelDisplay
 * @param display The display.
 * @param origin Set to the area's top-left corner, or may be `NULL`.
 * @param size Set to the area's size, or may be `NULL`.
 * @return `true` if an area has changed, or `false` if none has, or the
 * display is invalid, when @p origin and @p size are zero.
 *
 * In a draw callback, it's the area being drawn, which is all the callback
 * has to redraw, and all a backend has to send to the screen: what's drawn
 * outside it may not be shown, so a callback should mark what it changes with
 * pix_display_invalidate() before it's drawn. Otherwise, it's the area waiting
 * to be.
 */
bool pix_display_dirty(pix_display_t *display, pix_point_t *origin,
                       pix_size_t *size);

/**
 * @brief Return a display's size, in pixels, which is its bitmap's in a draw
 * callback, and doesn't change.
 * @ingroup PixelDisplay
 * @param display The display.
 * @return Its size, or zero if @p display is invalid.
 */
pix_size_t pix_display_size(const pix_display_t *display);

/**
 * @brief Deinitialize a display and release it back to the pool.
 * @ingroup PixelDisplay
 * @param display The display to deinitialize. Safe to call on NULL.
 */
void pix_display_deinit(pix_display_t *display);

/** @} */

///////////////////////////////////////////////////////////////////////////////
// DISPLAY MANAGER

/** @name Display manager
 * @{ */

/**
 * @brief The display manager, which posts a display's draw as an event.
 * @ingroup Pixel
 *
 * The counterpart of HID's hid_t: HID turns input into events, and this
 * turns "a display can draw" into events, which are drawn by whichever
 * worker takes them. There's one, as there's one hid_t, and every display
 * belongs to it.
 *
 * @code
 *   pix_t *pix = pix_init(queue);
 *
 *   // In the run loop's poll callback, on any worker
 *   pix_poll(pix);
 *
 *   // In its event handler
 *   if (pix_event_owned(pix, event)) {
 *     pix_draw(pix, event);
 *   }
 * @endcode
 *
 * Without a run loop, call pix_poll(), then pop the queue and pix_draw()
 * what's the display manager's.
 */
typedef struct pix_t pix_t;

/**
 * @brief Start the display manager, which posts draws to a queue.
 * @ingroup Pixel
 * @param queue The queue to post draws to, such as the run loop's.
 * @return The display manager, or `NULL` if @p queue is `NULL`, or it's
 * already started.
 */
pix_t *pix_init(sys_event_queue_t *queue);

/**
 * @brief Stop the display manager. Draws which are still queued aren't drawn.
 * @ingroup Pixel
 * @param pix The display manager. Safe to call on `NULL`.
 */
void pix_deinit(pix_t *pix);

/**
 * @brief Poll the displays, and post a draw for each which is due.
 * @ingroup Pixel
 * @param pix The display manager.
 * @return `true` if a draw was posted.
 *
 * Draws are posted without it too, as a display's invalidated, once a draw's
 * done, and when a backend which can says it's ready, such as the Presto's
 * panel once a swap has happened; this posts the rest, those whose interval
 * has passed since, and a main worker's display, such as SDL's, which only
 * this posts.
 *
 * Polls every display's backend, and posts a draw for each which has changed
 * (see pix_display_invalidate()), whose interval has passed (see
 * pix_display_set_interval()), whose backend is ready, and which has a draw
 * callback (see `pix_display_set_callback()`), unless one is already posted.
 * A display whose backend is the main worker's, such as SDL's, is only
 * polled on the main worker, and its draw is posted to the main ring (see
 * sys_runloop_post_main()). Safe on any worker, and on several at once.
 */
bool pix_poll(pix_t *pix);

/**
 * @brief Whether an event is a draw the display manager posted.
 * @ingroup Pixel
 * @param pix The display manager.
 * @param event An event taken from the queue.
 * @return `true` if it's a display's draw, for pix_draw().
 */
bool pix_event_owned(const pix_t *pix, sys_event_t event);

/**
 * @brief Draw the display an event's for, on this worker.
 * @ingroup Pixel
 * @param pix The display manager.
 * @param event An event for which pix_event_owned() is `true`.
 * @return `true` if it was drawn: its backend is locked, its draw callback
 * run, and it's unlocked again.
 *
 * What's invalidated while it draws is drawn by the next one, once the
 * display's ready again. An event for a display which has been deinitialized
 * since is ignored.
 */
bool pix_draw(pix_t *pix, sys_event_t event);

/** @} */

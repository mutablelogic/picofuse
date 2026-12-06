#include "private.h"
#include <picofuse/sys/debugf.h>
#include <picofuse/sys/sleep.h>
#include <stddef.h>
#include <string.h>

///////////////////////////////////////////////////////////////////////////////
// GLOBALS

// Not static - poll.c's own pix_poll() iterates this too (see private.h's
// own extern declaration).
pix_display_t _pix_display_pool[PIX_DISPLAY_POOL_CAPACITY] = {0};

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

static inline bool _pix_display_valid(const pix_display_t *display) {
  return display != NULL && display->ops != NULL;
}

/** @brief Claims a free slot from the static instance pool, or NULL if
 * every slot is already in use. */
static inline pix_display_t *_pix_display_pool_claim(void) {
  for (size_t i = 0; i < PIX_DISPLAY_POOL_CAPACITY; i++) {
    if (_pix_display_pool[i].ops == NULL) {
      return &_pix_display_pool[i];
    }
  }
  return NULL;
}

pix_display_t *_pix_display_alloc(const pix_display_ops_t *ops, pix_size_t size,
                                  pix_format_t format) {
  if (ops == NULL) {
    return NULL;
  }

  _PIX_DISPLAY_LOCK();
  pix_display_t *display = _pix_display_pool_claim();
  if (display != NULL) {
    memset(display->context, 0, sizeof(display->context));
    // Seed the dirty rect to the whole display, so it's due a flush right
    // away - see _pix_display_alloc()'s own doc.
    display->dirty_origin = (pix_point_t){0};
    display->dirty_size = size;
    display->drawn_origin = (pix_point_t){0};
    display->drawn_size = (pix_size_t){0};
    display->drawing = false;
    display->interval_ms = 0;
    display->drawn = false;
    display->ts = 0;
    display->draw = NULL;
    display->draw_userdata = NULL;
    display->bitmap = (pix_bitmap_t){.data = NULL,
                                     .size = size,
                                     .stride = 0,
                                     .fmt = format,
                                     .op = PIX_BLEND};
    sys_atomic_init(&display->polling, 0);
    sys_atomic_init(&display->posted, 0);
    sys_atomic_init(&display->asked, 0);
    display->ops = ops;
  }
  _PIX_DISPLAY_UNLOCK();
  return display;
}

void *_pix_display_context(const pix_display_t *display) {
  return _pix_display_valid(display) ? (void *)display->context : NULL;
}

void _pix_display_free(pix_display_t *display) {
  if (!_pix_display_valid(display)) {
    return;
  }
  // With its flags, so a display which takes the slot next starts clear, and
  // an event for this one which is still queued isn't drawn
  _PIX_DISPLAY_LOCK();
  sys_atomic_set(&display->posted, 0);
  sys_atomic_set(&display->asked, 0);
  sys_atomic_set(&display->polling, 0);
  display->ops = NULL;
  _PIX_DISPLAY_UNLOCK();
}

bool _pix_display_due(pix_display_t *display, uint64_t now) {
  _PIX_DISPLAY_LOCK();
  bool due = display->draw != NULL && display->dirty_size.w > 0 &&
             display->dirty_size.h > 0 &&
             (!display->drawn || now - display->ts >= display->interval_ms);
  _PIX_DISPLAY_UNLOCK();
  return due;
}

bool _pix_display_draw(pix_display_t *display) {
  // Snapshot together, under the same lock pix_display_set_callback() uses
  // to write them - otherwise a concurrent call to it could change `draw`
  // (or clear it to NULL) between the check below and the call further
  // down, or pair a new `draw` with a stale `draw_userdata`. The dirty area
  // becomes the area being drawn, and is empty again, so what's invalidated
  // while it's drawn is drawn next time.
  _PIX_DISPLAY_LOCK();
  pix_display_draw_t draw = display->draw;
  void *draw_userdata = display->draw_userdata;
  bool can = draw != NULL && display->ops->lock != NULL &&
             display->ops->unlock != NULL;
  if (can) {
    display->drawn_origin = display->dirty_origin;
    display->drawn_size = display->dirty_size;
    display->dirty_origin = (pix_point_t){0};
    display->dirty_size = (pix_size_t){0};
  }
  _PIX_DISPLAY_UNLOCK();
  if (!can) {
    return false;
  }

  // Dirty again, if the backend can't be locked, so it's drawn next time
  pix_bitmap_t *bitmap = display->ops->lock(display);
  if (bitmap == NULL) {
    pix_display_invalidate(display, display->drawn_origin, display->drawn_size);
    return false;
  }

  // Draw and then unlock
  _PIX_DISPLAY_LOCK();
  display->drawing = true;
  _PIX_DISPLAY_UNLOCK();
  draw(display, bitmap, draw_userdata);
  _PIX_DISPLAY_LOCK();
  display->drawing = false;
  _PIX_DISPLAY_UNLOCK();
  display->ops->unlock(display);
  return true;
}

// The smallest rectangle which covers both, where an empty one covers nothing
static void _pix_display_union(pix_point_t *origin, pix_size_t *size,
                               pix_point_t other_origin, pix_size_t other_size) {
  if (other_size.w == 0 || other_size.h == 0) {
    return;
  }
  if (size->w == 0 || size->h == 0) {
    *origin = other_origin;
    *size = other_size;
    return;
  }
  int32_t left = origin->x < other_origin.x ? origin->x : other_origin.x;
  int32_t top = origin->y < other_origin.y ? origin->y : other_origin.y;
  int32_t right = (int32_t)origin->x + size->w;
  int32_t other_right = (int32_t)other_origin.x + other_size.w;
  int32_t bottom = (int32_t)origin->y + size->h;
  int32_t other_bottom = (int32_t)other_origin.y + other_size.h;
  right = right > other_right ? right : other_right;
  bottom = bottom > other_bottom ? bottom : other_bottom;
  *origin = (pix_point_t){.x = (int16_t)left, .y = (int16_t)top};
  *size = (pix_size_t){.w = (uint16_t)(right - left), .h = (uint16_t)(bottom - top)};
}

///////////////////////////////////////////////////////////////////////////////
// PUBLIC METHODS

void pix_display_set_callback(pix_display_t *display,
                              pix_display_draw_t callback, void *userdata) {
  if (!_pix_display_valid(display)) {
    return;
  }
  _PIX_DISPLAY_LOCK();
  display->draw = callback;
  display->draw_userdata = userdata;
  _PIX_DISPLAY_UNLOCK();
}

void pix_display_set_interval(pix_display_t *display, uint32_t interval_ms) {
  if (!_pix_display_valid(display)) {
    return;
  }
  _PIX_DISPLAY_LOCK();
  display->interval_ms = interval_ms;
  _PIX_DISPLAY_UNLOCK();
}

void pix_display_invalidate(pix_display_t *display, pix_point_t origin,
                            pix_size_t size) {
  if (!_pix_display_valid(display)) {
    return;
  }

  // Clipped to the display
  pix_size_t bounds = display->bitmap.size;
  int32_t left = origin.x < 0 ? 0 : origin.x;
  int32_t top = origin.y < 0 ? 0 : origin.y;
  int32_t right = (int32_t)origin.x + size.w;
  int32_t bottom = (int32_t)origin.y + size.h;
  right = right > bounds.w ? bounds.w : right;
  bottom = bottom > bounds.h ? bounds.h : bottom;
  if (right <= left || bottom <= top) {
    return;
  }

  _PIX_DISPLAY_LOCK();
  _pix_display_union(&display->dirty_origin, &display->dirty_size,
                     (pix_point_t){.x = (int16_t)left, .y = (int16_t)top},
                     (pix_size_t){.w = (uint16_t)(right - left),
                                  .h = (uint16_t)(bottom - top)});
  _PIX_DISPLAY_UNLOCK();

  // Posted now, if it's ready and due, rather than at the next poll
  _pix_display_post(display);
}

void pix_display_invalidate_all(pix_display_t *display) {
  if (!_pix_display_valid(display)) {
    return;
  }
  pix_display_invalidate(display, (pix_point_t){0}, display->bitmap.size);
}

bool pix_display_dirty(pix_display_t *display, pix_point_t *origin,
                       pix_size_t *size) {
  pix_point_t o = {0};
  pix_size_t z = {0};
  if (_pix_display_valid(display)) {
    _PIX_DISPLAY_LOCK();
    o = display->drawing ? display->drawn_origin : display->dirty_origin;
    z = display->drawing ? display->drawn_size : display->dirty_size;
    _PIX_DISPLAY_UNLOCK();
  }
  if (origin != NULL) {
    *origin = o;
  }
  if (size != NULL) {
    *size = z;
  }
  return z.w > 0 && z.h > 0;
}

// Set when it's allocated, and not changed, so it's read without the lock
pix_size_t pix_display_size(const pix_display_t *display) {
  return _pix_display_valid(display) ? display->bitmap.size : (pix_size_t){0};
}

void pix_display_deinit(pix_display_t *display) {
  if (!_pix_display_valid(display)) {
    return;
  }

  // Claim the display for teardown the same way pix_poll()'s own
  // _pix_poll_claim() claims it for a poll round - observing `polling == 0`
  // and setting it back to 1 have to happen as one step under the pool
  // lock, not as a separate unlocked check-then-act, otherwise a
  // pix_poll() on another thread/core could slip in and claim the display
  // for itself in the gap between this function seeing `polling` hit 0 and
  // actually calling ops->deinit(), racing teardown against an in-flight
  // poll/draw. Held through _pix_display_free() below, so no pix_poll()
  // can claim this display at all from here on.
  for (;;) {
    _PIX_DISPLAY_LOCK();
    if (sys_atomic_get(&display->polling) == 0) {
      sys_atomic_set(&display->polling, 1);
      _PIX_DISPLAY_UNLOCK();
      break;
    }
    _PIX_DISPLAY_UNLOCK();
    sys_sleep_ms(1);
  }

  sys_debugf("pix", "pix_display_deinit: deinit display %p", (void *)display);
  if (display->ops->deinit != NULL) {
    display->ops->deinit(display);
  }
  _pix_display_free(display);
}

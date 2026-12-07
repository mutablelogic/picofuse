#include "private.h"
#include <picofuse/sys/runloop.h>
#include <picofuse/sys/sleep.h>
#include <picofuse/sys/timestamp.h>
#include <stddef.h>
#include <stdint.h>

#ifndef SYSTEM_NAME_PICO
#include <pthread.h>
pthread_mutex_t _pix_display_lock = PTHREAD_MUTEX_INITIALIZER;
#endif

///////////////////////////////////////////////////////////////////////////////
// GLOBALS

// The display manager, as there's one (see pix_init())
static pix_t _pix_instance = {0};

// The slot each poll starts from, a slot on each time, so every display gets
// the queue's room in turn
static sys_atomic_t _pix_poll_start = {0};

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

static bool _pix_valid(const pix_t *pix) {
  return pix == &_pix_instance && pix->queue != NULL;
}

/** @brief Clears every display's posted draw, so none is lost to a queue the
 * display manager no longer posts to. */
static void _pix_unpost_all(void) {
  for (size_t i = 0; i < PIX_DISPLAY_POOL_CAPACITY; i++) {
    sys_atomic_set(&_pix_display_pool[i].posted, 0);
  }
}

/** @brief Tries to claim @p display (see pix_display_t::polling's own doc)
 * for an in-flight poll - `false` if it isn't allocated, or is already
 * claimed by a concurrent pix_poll() on another thread/core. */
static bool _pix_poll_claim(pix_display_t *display) {
  _PIX_DISPLAY_LOCK();
  bool claimed = display->ops != NULL && sys_atomic_get(&display->polling) == 0;
  if (claimed) {
    sys_atomic_set(&display->polling, 1);
  }
  _PIX_DISPLAY_UNLOCK();
  return claimed;
}

/** @brief Posts a claimed display's draw, unless it's posted already, if it's
 * due and its backend's ready. Cleared again if the queue's full, so it's
 * posted at the next poll. */
static bool _pix_post(pix_t *pix, pix_display_t *display) {
  if (sys_atomic_get(&display->posted) != 0u) {
    return false;
  }
  bool ready = display->ops->poll == NULL || display->ops->poll(display);
  if (!ready || !_pix_display_due(display, sys_timestamp_ms())) {
    return false;
  }
  // Set first, as the worker which takes it may draw it at once
  sys_atomic_set(&display->posted, 1);
  sys_event_t event = (sys_event_t)display;
  bool pushed = display->ops->main ? sys_event_queue_try_push_main(pix->queue, event)
                                   : sys_event_queue_try_push(pix->queue, event);
  if (!pushed) {
    sys_atomic_set(&display->posted, 0);
  }
  return pushed;
}

/** @brief Lets a claimed display go, and posts it then if it was asked to be
 * while it was claimed (see _pix_display_post()). */
static void _pix_release(pix_display_t *display) {
  sys_atomic_set(&display->polling, 0);
  uint32_t asked = 1;
  if (sys_atomic_get(&display->asked) != 0u && sys_atomic_compare_swap(&display->asked, &asked, 0)) {
    _pix_display_post(display);
  }
}

/**
 * The backend's asked whether it's ready, under the claim, so a signal which
 * comes late, after another draw's started, doesn't post one too soon. One
 * which is claimed, by a poll or draw, is asked to be posted once it's let
 * go, so a signal isn't lost. A main worker's display, such as SDL's, is
 * only posted by pix_poll() there, as its poll has to be on its own thread.
 */
void _pix_display_post(pix_display_t *display) {
  pix_t *pix = &_pix_instance;
  if (display == NULL || !_pix_valid(pix)) {
    return;
  }
  const pix_display_ops_t *ops = display->ops;
  if (ops == NULL || ops->main) {
    return;
  }
  if (!_pix_poll_claim(display)) {
    sys_atomic_set(&display->asked, 1);
    return;
  }
  _pix_post(pix, display);
  _pix_release(display);
}

///////////////////////////////////////////////////////////////////////////////
// PUBLIC METHODS

pix_t *pix_init(sys_event_queue_t *queue) {
  if (queue == NULL) {
    return NULL;
  }
  _PIX_DISPLAY_LOCK();
  bool started = _pix_instance.queue != NULL;
  if (!started) {
    _pix_instance.queue = queue;
  }
  _PIX_DISPLAY_UNLOCK();
  if (started) {
    return NULL;
  }
  _pix_unpost_all();
  return &_pix_instance;
}

void pix_deinit(pix_t *pix) {
  if (!_pix_valid(pix)) {
    return;
  }
  _PIX_DISPLAY_LOCK();
  pix->queue = NULL;
  _PIX_DISPLAY_UNLOCK();
  _pix_unpost_all();
}

/**
 * PIX_DISPLAY_POOL_CAPACITY is small (a handful of displays at most), so a
 * linear scan of the whole pool, every call, is the efficient answer. Each
 * display is claimed while it's polled, so a worker polling at the same time
 * skips it, and a display whose draw is posted isn't polled until it's drawn.
 */
bool pix_poll(pix_t *pix) {
  if (!_pix_valid(pix)) {
    return false;
  }
  bool main = sys_runloop_main();
  bool posted = false;
  size_t start = sys_atomic_inc(&_pix_poll_start) % PIX_DISPLAY_POOL_CAPACITY;
  for (size_t n = 0; n < PIX_DISPLAY_POOL_CAPACITY; n++) {
    pix_display_t *display = &_pix_display_pool[(start + n) % PIX_DISPLAY_POOL_CAPACITY];
    if (!_pix_poll_claim(display)) {
      continue;
    }

    // The main worker's, such as SDL's, are only polled there
    if ((!display->ops->main || main) && _pix_post(pix, display)) {
      posted = true;
    }
    _pix_release(display);
  }
  return posted;
}

bool pix_event_owned(const pix_t *pix, sys_event_t event) {
  if (!_pix_valid(pix) || event == NULL) {
    return false;
  }

  // Compare addresses as integers, as they may not point into the same object
  uintptr_t start = (uintptr_t)_pix_display_pool;
  uintptr_t at = (uintptr_t)event;
  return at >= start && at - start < sizeof(_pix_display_pool) &&
         (at - start) % sizeof(pix_display_t) == 0;
}

bool pix_draw(pix_t *pix, sys_event_t event) {
  if (!pix_event_owned(pix, event)) {
    return false;
  }
  pix_display_t *display = (pix_display_t *)event;

  // Claimed, once a poll which has it for a moment lets it go. A display which
  // was deinitialized, or whose draw isn't posted, isn't drawn; nor is the main
  // worker's off it, from an event for a display which had its slot before,
  // as its own is in the main ring.
  bool main = sys_runloop_main();
  for (;;) {
    _PIX_DISPLAY_LOCK();
    bool gone = display->ops == NULL || sys_atomic_get(&display->posted) == 0u ||
                (display->ops->main && !main);
    bool claimed = !gone && sys_atomic_get(&display->polling) == 0u;
    if (claimed) {
      sys_atomic_set(&display->polling, 1);
    }
    _PIX_DISPLAY_UNLOCK();
    if (gone) {
      return false;
    }
    if (claimed) {
      break;
    }
    sys_sleep_ms(1);
  }

  // Its `ts` advances once it's drawn, so one whose backend couldn't be locked
  // is posted again at the next poll, without waiting for its interval
  uint64_t now = sys_timestamp_ms();
  bool drawn = _pix_display_draw(display);
  if (drawn) {
    display->ts = now;
    display->drawn = true;
  }
  // What was invalidated while it drew is posted as it's let go, if its
  // backend's ready already, as one which doesn't wait for its refresh is;
  // not after a draw whose backend couldn't be locked, which puts its area
  // back, or it'd be posted again at once, and again: the next poll posts it
  sys_atomic_set(&display->posted, 0);
  if (!drawn) {
    sys_atomic_set(&display->asked, 0);
  }
  _pix_release(display);
  return drawn;
}

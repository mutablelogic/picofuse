#include "private.h"
#include <picofuse/sys.h>
#include <stddef.h>
#include <stdint.h>

// How often sys_event_queue_pop()/sys_event_queue_timed_pop() re-check the
// queue while waiting, since a wakeup can rarely be missed
#define _SYS_EVENT_QUEUE_POP_POLL_MS 50u

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

/** @brief Returns the ring index following `index`, wrapping at its capacity. */
static size_t _sys_event_ring_next(const _sys_event_ring_t *ring, size_t index) {
  size_t next = index + 1;
  return next == ring->capacity ? 0 : next;
}

/** @brief Pops the event at the ring's tail, or returns NULL if it's empty. Caller
 * must hold the queue's lock. */
static sys_event_t _sys_event_ring_pop(_sys_event_ring_t *ring) {
  if (ring->count == 0) {
    return NULL;
  }

  sys_event_t event = ring->items[ring->tail];
  ring->items[ring->tail] = NULL;
  ring->tail = _sys_event_ring_next(ring, ring->tail);
  ring->count--;
  return event;
}

/** @brief Pushes an event at the ring's head, overwriting the oldest if it's full
 * and overwrite is set, or else failing. Caller must hold the queue's lock. */
static bool _sys_event_ring_push(_sys_event_ring_t *ring, sys_event_t event,
                                 bool overwrite) {
  if (ring->count == ring->capacity && !overwrite) {
    return false;
  }

  ring->items[ring->head] = event;
  ring->head = _sys_event_ring_next(ring, ring->head);
  if (ring->count == ring->capacity) {
    ring->tail = ring->head;
  } else {
    ring->count++;
  }
  return true;
}

/** @brief Pushes to a ring, and wakes the consumers (see sys/event.h). */
static bool _sys_event_queue_push(sys_event_queue_t *queue, bool main,
                                  sys_event_t event, bool overwrite) {
  // Safe to call from IRQ context (HID timer/gpio event sources): the
  // queue lock never blocks (see _sys_event_queue_lock), and
  // sys_cond_broadcast() is IRQ-safe too (see src/sys/pico/cond.c).
  if (event == NULL || !_sys_event_queue_valid_unlocked(queue)) {
    return false;
  }

  _sys_event_queue_lock(queue);
  bool pushed = !queue->shutdown &&
                _sys_event_ring_push(main ? &queue->main : &queue->any, event, overwrite);
  _sys_event_queue_unlock(queue);

  return pushed && sys_cond_broadcast(queue->not_empty);
}

/** @brief Pops from main first, if it's taken, and then any. Caller must hold the
 * queue's lock. */
static sys_event_t _sys_event_queue_pop_locked(sys_event_queue_t *queue, bool main) {
  sys_event_t event = main ? _sys_event_ring_pop(&queue->main) : NULL;
  return event != NULL ? event : _sys_event_ring_pop(&queue->any);
}

/** @brief Pops the next event, from main as well if it's taken, waiting up to
 * timeout_ms, or until shutdown if it's 0. */
static sys_event_t _sys_event_queue_wait(sys_event_queue_t *queue, bool main,
                                         uint32_t timeout_ms) {
  if (!_sys_event_queue_valid_unlocked(queue)) {
    return NULL;
  }

  uint64_t deadline = timeout_ms == 0 ? UINT64_MAX : sys_timestamp_ms() + timeout_ms;

  // queue->mutex/not_empty are a best-effort, low-latency wakeup hint, not
  // required for correctness: pushes from IRQ context don't serialize with
  // this "check queue, then wait" step via queue->mutex (see
  // _sys_event_queue_push), so a wakeup can rarely be missed. This loop
  // always re-checks the actual (lock-protected) queue, and waits at most
  // _SYS_EVENT_QUEUE_POP_POLL_MS at a time, so a missed wakeup costs one
  // extra bounded iteration, never a lost event or a hang.
  for (;;) {
    _sys_event_queue_lock(queue);
    sys_event_t event = _sys_event_queue_pop_locked(queue, main);
    bool shutdown = queue->shutdown;
    _sys_event_queue_unlock(queue);

    if (event != NULL) {
      return event;
    }
    if (shutdown) {
      return NULL;
    }

    uint64_t now = sys_timestamp_ms();
    if (now >= deadline) {
      return NULL;
    }
    uint64_t remaining = deadline - now;
    if (remaining > _SYS_EVENT_QUEUE_POP_POLL_MS) {
      remaining = _SYS_EVENT_QUEUE_POP_POLL_MS;
    }

    if (!sys_mutex_lock(queue->mutex)) {
      return NULL;
    }
    sys_cond_timedwait(queue->not_empty, queue->mutex, (uint32_t)remaining);
    sys_mutex_unlock(queue->mutex);
  }
}

///////////////////////////////////////////////////////////////////////////////
// PUBLIC METHODS

/** @brief Push an event, overwriting the oldest entry if full (see
 * sys/event.h). */
bool sys_event_queue_push(sys_event_queue_t *queue, sys_event_t event) {
  return _sys_event_queue_push(queue, false, event, true);
}

/** @brief Try to push an event without overwriting (see sys/event.h). */
bool sys_event_queue_try_push(sys_event_queue_t *queue, sys_event_t event) {
  return _sys_event_queue_push(queue, false, event, false);
}

/** @brief Push an event for the main worker, overwriting its oldest if full. */
bool sys_event_queue_push_main(sys_event_queue_t *queue, sys_event_t event) {
  return _sys_event_queue_push(queue, true, event, true);
}

/** @brief Try to push an event for the main worker without overwriting. */
bool sys_event_queue_try_push_main(sys_event_queue_t *queue, sys_event_t event) {
  return _sys_event_queue_push(queue, true, event, false);
}

/** @brief Peek at the next event in the any ring without removing it. */
sys_event_t sys_event_queue_peek(sys_event_queue_t *queue) {
  // Deliberately unlocked: pairs with sys_event_queue_lock()/unlock() (see
  // their doc comments), which callers already hold around this call.
  // Locking here too would self-deadlock against that outer lock.
  if (!_sys_event_queue_valid_unlocked(queue) || queue->any.count == 0) {
    return NULL;
  }

  return queue->any.items[queue->any.tail];
}

/** @brief Pop the next event from either ring, blocking until one is available or
 * shutdown. */
sys_event_t sys_event_queue_pop(sys_event_queue_t *queue) {
  return _sys_event_queue_wait(queue, true, 0);
}

/** @brief Pop the next event from either ring without blocking. */
sys_event_t sys_event_queue_try_pop(sys_event_queue_t *queue) {
  if (!_sys_event_queue_valid_unlocked(queue)) {
    return NULL;
  }

  _sys_event_queue_lock(queue);
  sys_event_t event = _sys_event_queue_pop_locked(queue, true);
  _sys_event_queue_unlock(queue);
  return event;
}

/** @brief Pop the next event from either ring with a timeout. */
sys_event_t sys_event_queue_timed_pop(sys_event_queue_t *queue, uint32_t timeout_ms) {
  return _sys_event_queue_wait(queue, true, timeout_ms);
}

/** @brief Pop the next event for a worker: main's first, for the main worker, then
 * any's. */
sys_event_t sys_event_queue_timed_pop_worker(sys_event_queue_t *queue, bool main,
                                             uint32_t timeout_ms) {
  return _sys_event_queue_wait(queue, main, timeout_ms);
}

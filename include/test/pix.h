/**
 * @file pix.h
 * @brief A test's displays drawn without a run loop.
 *
 * test_pix_poll() does what a run loop does with the display manager: it polls
 * the displays, which posts each one's draw, and then draws what's posted. A
 * test which doesn't run a run loop calls it where it would poll.
 */
#pragma once
#include <picofuse/pix.h>
#include <picofuse/sys.h>
#include <stdbool.h>

/**
 * @brief The test's display manager, started on first use, and its queue.
 */
static inline pix_t *test_pix(sys_event_queue_t **queue) {
  static sys_event_queue_t *_queue = NULL;
  static pix_t *_pix = NULL;
  if (_pix == NULL) {
    _queue = sys_event_queue_init(PIX_DISPLAY_POOL_CAPACITY);
    _pix = _queue != NULL ? pix_init(_queue) : NULL;
    if (_pix == NULL) {
      sys_panicf("test_pix: the display manager can't start");
    }
  }
  if (queue != NULL) {
    *queue = _queue;
  }
  return _pix;
}

/**
 * @brief Polls the displays, and draws each whose draw is posted.
 * @return `true` if a display was drawn.
 */
static inline bool test_pix_poll(void) {
  sys_event_queue_t *queue;
  pix_t *pix = test_pix(&queue);
  pix_poll(pix);
  bool drawn = false;
  for (;;) {
    sys_event_t event = sys_event_queue_try_pop(queue);
    if (event == NULL) {
      break;
    }
    if (pix_draw(pix, event)) {
      drawn = true;
    }
  }
  return drawn;
}

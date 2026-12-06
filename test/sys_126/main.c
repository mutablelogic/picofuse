#include <picofuse/sys.h>
#include <stdint.h>
#include <test/test.h>

// An event queue's two rings, any and main (#146): each in order, with its own
// capacity, and a worker other than the main one never takes main's; then the
// run loop on every core, where events posted to main, before it starts and
// from a timer callback (an interrupt on a Pico), are only handled on worker
// 0, in order, while the other workers take the rest; and with one worker,
// both drain.

#define ANY 200u    // events for any worker, queued before the run starts
#define MAIN 32u    // events for the main worker, queued before the run starts
#define TIMED 20u   // events for the main worker, posted from a timer callback
#define KIND_MAIN 0x10000u

#define EVENT(kind, n) ((sys_event_t)(uintptr_t)((kind) | ((n) + 1u)))
#define NUMBER(event) ((uint32_t)((uintptr_t)(event) & 0xFFFFu) - 1u)
#define IS_MAIN(event) (((uintptr_t)(event) & KIND_MAIN) != 0u)

///////////////////////////////////////////////////////////////////////////////
// THE RINGS

static void _rings(void) {
  test_assert(sys_event_queue_init_main(0, 2) == NULL);
  test_assert(sys_event_queue_init_main(4, 0) == NULL);

  sys_event_queue_t *queue = sys_event_queue_init_main(4, 2);
  test_assert(queue != NULL);

  // Main's capacity is its own: full at 2, and push overwrites its oldest
  test_assert(sys_event_queue_push(queue, EVENT(0, 1)));
  test_assert(sys_event_queue_push(queue, EVENT(0, 2)));
  test_assert(sys_event_queue_push_main(queue, EVENT(KIND_MAIN, 10)));
  test_assert(sys_event_queue_try_push_main(queue, EVENT(KIND_MAIN, 11)));
  test_assert(!sys_event_queue_try_push_main(queue, EVENT(KIND_MAIN, 12)));
  test_assert(sys_event_queue_push_main(queue, EVENT(KIND_MAIN, 12))); // 10 goes
  test_assert(sys_event_queue_size(queue) == 4);
  test_assert(!sys_event_queue_empty(queue));

  // Another worker takes any's only, in order, and then times out
  test_assert(sys_event_queue_timed_pop_worker(queue, false, 1) == EVENT(0, 1));
  test_assert(sys_event_queue_timed_pop_worker(queue, false, 1) == EVENT(0, 2));
  test_assert(sys_event_queue_timed_pop_worker(queue, false, 10) == NULL);
  test_assert(sys_event_queue_size(queue) == 2);

  // The main worker takes main's first, in order
  test_assert(sys_event_queue_push(queue, EVENT(0, 3)));
  test_assert(sys_event_queue_timed_pop_worker(queue, true, 1) == EVENT(KIND_MAIN, 11));
  test_assert(sys_event_queue_timed_pop_worker(queue, true, 1) == EVENT(KIND_MAIN, 12));
  test_assert(sys_event_queue_timed_pop_worker(queue, true, 1) == EVENT(0, 3));
  test_assert(sys_event_queue_empty(queue));

  // Any's capacity is its own too
  for (uint32_t i = 0; i < 4; i++) {
    test_assert(sys_event_queue_try_push(queue, EVENT(0, i)));
  }
  test_assert(!sys_event_queue_try_push(queue, EVENT(0, 4)));
  test_assert(sys_event_queue_try_push_main(queue, EVENT(KIND_MAIN, 0)));

  // The plain pops take both, main's first, and peek sees only any's
  test_assert(sys_event_queue_peek(queue) == EVENT(0, 0));
  test_assert(sys_event_queue_try_pop(queue) == EVENT(KIND_MAIN, 0));
  test_assert(sys_event_queue_pop(queue) == EVENT(0, 0));
  test_assert(sys_event_queue_timed_pop(queue, 1) == EVENT(0, 1));

  // Nothing's pushed to either once it's shut down
  sys_event_queue_shutdown(queue);
  test_assert(!sys_event_queue_push_main(queue, EVENT(KIND_MAIN, 1)));
  test_assert(!sys_event_queue_try_push_main(queue, EVENT(KIND_MAIN, 1)));
  sys_event_queue_deinit(queue);
  sys_printf("[sys_126] rings: in order, each its own capacity\n");
}

///////////////////////////////////////////////////////////////////////////////
// THE RUN LOOP

// Each worker's index: on a Pico, a worker's pinned to its core
#if defined(SYSTEM_NAME_PICO)
#define _worker sys_thread_core()
static void on_init(uint8_t worker_index) { test_assert(worker_index == sys_thread_core()); }
#else
static _Thread_local uint8_t _worker = UINT8_MAX;
static void on_init(uint8_t worker_index) { _worker = worker_index; }
#endif
static sys_atomic_t _handled;
static sys_atomic_t _main_elsewhere; // main's events handled off worker 0
static sys_atomic_t _any_elsewhere;  // any's handled off worker 0
static uint32_t _main_next;          // the next of main's expected, on worker 0 only
static bool _main_in_order;
static sys_atomic_t _timed;
static uint32_t _expected;

static void on_event(sys_event_t event) {
  if (IS_MAIN(event)) {
    if (_worker != 0) {
      sys_atomic_inc(&_main_elsewhere);
    } else {
      _main_in_order = _main_in_order && NUMBER(event) == _main_next;
      _main_next = NUMBER(event) + 1u;
    }
  } else {
    if (_worker != 0) {
      sys_atomic_inc(&_any_elsewhere);
    }
    sys_sleep_ms(1); // so each worker has some, and worker 0 main's meanwhile
  }
  if (sys_atomic_inc(&_handled) == _expected) {
    sys_runloop_shutdown(0);
  }
}

// Main's events from a timer callback, numbered after those queued first
static void on_timer(sys_timer_t *timer) {
  (void)timer;
  uint32_t n = sys_atomic_get(&_timed);
  if (n < TIMED && sys_runloop_post_main(EVENT(KIND_MAIN, MAIN + n))) {
    sys_atomic_set(&_timed, n + 1u);
  }
}

static void _run(uint8_t workers) {
  sys_event_queue_t *queue = sys_event_queue_init_main(ANY, MAIN + TIMED);
  test_assert(queue != NULL);
  for (uint32_t i = 0; i < ANY; i++) {
    test_assert(sys_event_queue_try_push(queue, EVENT(0, i)));
  }
  for (uint32_t i = 0; i < MAIN; i++) {
    test_assert(sys_event_queue_try_push_main(queue, EVENT(KIND_MAIN, i)));
  }
  sys_atomic_init(&_handled, 0);
  sys_atomic_init(&_main_elsewhere, 0);
  sys_atomic_init(&_any_elsewhere, 0);
  sys_atomic_init(&_timed, 0);
  _main_next = 0;
  _main_in_order = true;
  _expected = ANY + MAIN + TIMED;

  sys_timer_t *timer = sys_timer_init(5, on_timer, NULL);
  test_assert(timer != NULL && sys_timer_start(timer));
  test_assert(sys_runloop_run(workers, queue, on_init, on_event, NULL, NULL) == 0);
  sys_timer_deinit(timer);

  sys_printf("[sys_126] %u workers: %u handled, %u of any's off worker 0, %u of main's\n",
             (unsigned)workers, (unsigned)sys_atomic_get(&_handled),
             (unsigned)sys_atomic_get(&_any_elsewhere),
             (unsigned)sys_atomic_get(&_main_elsewhere));
  test_assert(sys_atomic_get(&_handled) == _expected);
  test_assert(sys_atomic_get(&_main_elsewhere) == 0);
  test_assert(_main_in_order && _main_next == MAIN + TIMED);
  if (workers != 1 && sys_thread_numcores() > 1) {
    test_assert(sys_atomic_get(&_any_elsewhere) > 0); // the others took some
  } else {
    test_assert(sys_atomic_get(&_any_elsewhere) == 0);
  }
  sys_event_queue_deinit(queue);
}

///////////////////////////////////////////////////////////////////////////////

test_main_sys(0) {
  _rings();
  _run(0); // every core
  _run(1); // one worker takes both
}

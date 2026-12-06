#include <picofuse/sys.h>
#include <stdint.h>
#include <test/test.h>

// Every worker polls: with the run loop on every core, each worker calls the
// poll callback, idle or not, and while worker 0 is held in a long event, the
// others keep polling; sys_runloop_main() is true only on worker 0's polls.

#define BLOCK_MS 200u // how long worker 0's event holds it

#if defined(SYSTEM_NAME_PICO)
#define _worker sys_thread_core() // a worker's pinned to its core
static void on_init(uint8_t worker_index) { test_assert(worker_index == sys_thread_core()); }
#else
static _Thread_local uint8_t _worker = UINT8_MAX;
static void on_init(uint8_t worker_index) { _worker = worker_index; }
#endif

static sys_atomic_t _blocking;      // set while worker 0's held
static sys_atomic_t _main_polls;    // polls on worker 0
static sys_atomic_t _other_polls;   // polls off worker 0
static sys_atomic_t _while_blocked; // polls off worker 0 while it's held
static sys_atomic_t _main_wrong;    // polls where sys_runloop_main() disagreed

static void on_poll(void) {
  bool main = sys_runloop_main();
  if (main != (_worker == 0)) {
    sys_atomic_inc(&_main_wrong);
  }
  if (_worker == 0) {
    sys_atomic_inc(&_main_polls);
    return;
  }
  sys_atomic_inc(&_other_polls);
  if (sys_atomic_get(&_blocking) != 0u) {
    sys_atomic_inc(&_while_blocked);
  }
}

// Main's event, on worker 0: holds it, then stops
static void on_event(sys_event_t event) {
  (void)event;
  test_assert(_worker == 0);
  sys_atomic_set(&_blocking, 1);
  sys_sleep_ms(BLOCK_MS);
  sys_atomic_set(&_blocking, 0);
  sys_runloop_shutdown(0);
}

test_main_sys(0) {
  sys_event_queue_t *queue = sys_event_queue_init(4);
  test_assert(queue != NULL);
  sys_atomic_init(&_blocking, 0);
  sys_atomic_init(&_main_polls, 0);
  sys_atomic_init(&_other_polls, 0);
  sys_atomic_init(&_while_blocked, 0);
  sys_atomic_init(&_main_wrong, 0);

  test_assert(sys_event_queue_try_push_main(queue, (sys_event_t)(uintptr_t)1));
  test_assert(sys_runloop_run(0, queue, on_init, on_event, on_poll, NULL) == 0);

  sys_printf("[sys_127] %u cores: %u polls on worker 0, %u on the others (%u while it "
             "was held), %u wrong about main\n",
             (unsigned)sys_thread_numcores(), (unsigned)sys_atomic_get(&_main_polls),
             (unsigned)sys_atomic_get(&_other_polls), (unsigned)sys_atomic_get(&_while_blocked),
             (unsigned)sys_atomic_get(&_main_wrong));
  test_assert(sys_atomic_get(&_main_wrong) == 0);
  test_assert(sys_atomic_get(&_main_polls) > 0);
  if (sys_thread_numcores() > 1) {
    // Every 5 ms or so while idle: well over 10 in 200 ms
    test_assert(sys_atomic_get(&_while_blocked) > 10);
  }
  sys_event_queue_deinit(queue);
}

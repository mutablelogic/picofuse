#include <picofuse/sys.h>
#include <test/test.h>

#include <stdbool.h>
#include <stdint.h>

// The Pico SDK's, which is in picofuse's own library
extern bool multicore_lockout_start_timeout_us(uint64_t timeout_us);
extern bool multicore_lockout_end_timeout_us(uint64_t timeout_us);

// Each core locks the other out, as a flash erase or write does (#113): core 0
// from the poll function, core 1 from an event, with the SDK's multicore
// lockout, which sys_init() and core 1's thread loop set up. Then core 0 locks
// out core 1 while core 1 waits on a mutex core 0 holds, which an interrupt
// reaches, where a pause between events couldn't.

static sys_atomic_t _worker_ready;
static sys_atomic_t _core0_done;
static sys_atomic_t _core1_done;
static sys_atomic_t _mutex_held;
static sys_atomic_t _core1_waiting;
static sys_atomic_t _mutex_done;
static sys_mutex_t *_mutex;

static void on_init(uint8_t worker_index) {
  if (worker_index == 1u) {
    sys_atomic_set(&_worker_ready, 1);
  }
}

// On core 1: locks out core 0, then waits on the mutex
static void on_event(sys_event_t event) {
  (void)event;
  if (sys_thread_core() != 1u) {
    return;
  }
  if (sys_atomic_get(&_core1_done) == 0u) {
    test_assert(multicore_lockout_start_timeout_us(100000));
    test_assert(multicore_lockout_end_timeout_us(100000));
    sys_atomic_set(&_core1_done, 1);
    return;
  }
  // Events left over from the first part arrive before core 0 holds the mutex
  if (sys_atomic_get(&_mutex_held) == 0u) {
    return;
  }
  sys_atomic_set(&_core1_waiting, 1);
  sys_mutex_lock(_mutex);
  sys_mutex_unlock(_mutex);
}

// On core 0: locks out core 1, then posts events until core 1 has had both
static void on_poll(void) {
  // Core 0's, as every worker polls
  if (!sys_runloop_main()) {
    return;
  }
  if (sys_atomic_get(&_worker_ready) == 0u || sys_atomic_get(&_mutex_done) != 0u) {
    return;
  }
  if (sys_atomic_get(&_core0_done) == 0u) {
    test_assert(multicore_lockout_start_timeout_us(100000));
    test_assert(multicore_lockout_end_timeout_us(100000));
    sys_atomic_set(&_core0_done, 1);
  }
  if (sys_atomic_get(&_core1_done) == 0u) {
    (void)sys_runloop_post((sys_event_t)(uintptr_t)1);
    return;
  }

  // Core 1 waiting on the mutex, held here
  sys_mutex_lock(_mutex);
  sys_atomic_set(&_mutex_held, 1);
  uint64_t start = sys_timestamp_ms();
  while (sys_atomic_get(&_core1_waiting) == 0u && sys_timestamp_ms() - start < 1000) {
    (void)sys_runloop_post((sys_event_t)(uintptr_t)1);
    sys_sleep_ms(5);
  }
  test_assert(sys_atomic_get(&_core1_waiting) != 0u);
  sys_sleep_ms(5);
  test_assert(multicore_lockout_start_timeout_us(100000));
  test_assert(multicore_lockout_end_timeout_us(100000));
  sys_mutex_unlock(_mutex);
  sys_atomic_set(&_mutex_done, 1);
  sys_runloop_shutdown(0);
}

test_main_sys(0) {
  sys_atomic_init(&_worker_ready, 0);
  sys_atomic_init(&_core0_done, 0);
  sys_atomic_init(&_core1_done, 0);
  sys_atomic_init(&_mutex_held, 0);
  sys_atomic_init(&_core1_waiting, 0);
  sys_atomic_init(&_mutex_done, 0);
  _mutex = sys_mutex_init();
  test_assert(_mutex != NULL);

  sys_event_queue_t *queue = sys_event_queue_init(8);
  test_assert(queue != NULL);
  test_assert(sys_runloop_run(2, queue, on_init, on_event, on_poll, NULL) == 0);
  test_assert(sys_atomic_get(&_core0_done) != 0u);
  test_assert(sys_atomic_get(&_core1_done) != 0u);
  test_assert(sys_atomic_get(&_mutex_done) != 0u);
  sys_printf("[sys_109] each core locked out the other, and core 1 while it waited\n");
  sys_event_queue_deinit(queue);
  sys_mutex_deinit(_mutex);
}

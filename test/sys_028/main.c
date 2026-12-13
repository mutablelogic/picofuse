#include <picofuse/sys.h>
#include <test/test.h>

// This test needs several genuinely simultaneous waiters distinct from the
// thread that issues signals - Pico only has one spare core (core1), so
// there's no way to have 2+ independent waiters blocked at once alongside
// the main thread driving the test. Not exercisable on a single-extra-core
// bare-metal target, so this test is a no-op there (same reasoning as
// test/sys_004).
#if !defined(SYSTEM_NAME_PICO)
#define NUM_WAITERS 5
#define NUM_SIGNALS 2
// Long enough that a signal sent once every waiter's waiting can't miss one, on a
// slow runner too: those which aren't signaled wait this long
#define WAIT_TIMEOUT_MS 1000
// Rounds tried, as one where a waiter times out before the last is waiting, on a
// very slow runner, can't be signaled as the test needs
#define NUM_ROUNDS 5

static sys_mutex_t *_mutex;
static sys_cond_t *_cond;
static sys_waitgroup_t *_wg;
static sys_atomic_t _signaled_count;
static sys_atomic_t _timed_out_count;
// Under the mutex: waiters in their timed wait, which they only enter, and leave,
// holding it; and those which have left it
static int _waiting;
static int _returned;

static void waiter(void *arg) {
  (void)arg;
  test_assert(sys_mutex_lock(_mutex));
  _waiting++;
  bool signaled = sys_cond_timedwait(_cond, _mutex, WAIT_TIMEOUT_MS);
  _waiting--;
  _returned++;
  test_assert(sys_mutex_unlock(_mutex));

  if (signaled) {
    sys_atomic_inc(&_signaled_count);
  } else {
    sys_atomic_inc(&_timed_out_count);
  }
  test_assert(sys_waitgroup_done(_wg));
}

// Once every waiter is blocked - counted under the mutex, held as the signals
// are issued, so none can have returned - issue fewer real signals than there
// are waiters: some waiters consume a real signal, the rest genuinely time out.
// This exercises the exact "more waiters than signals" imbalance the
// pending-signal accounting exists to handle correctly. Returns false, once
// they've all returned, if one timed out before the last was waiting.
static bool _round(void) {
  _waiting = 0;
  _returned = 0;
  sys_atomic_init(&_signaled_count, 0);
  sys_atomic_init(&_timed_out_count, 0);
  _wg = sys_waitgroup_init();
  test_assert(_wg != NULL);
  test_assert(sys_waitgroup_add(_wg, NUM_WAITERS));
  for (int i = 0; i < NUM_WAITERS; i++) {
    test_assert(sys_thread_create(waiter, NULL));
  }

  bool all = false;
  bool early = false;
  while (!all && !early) {
    test_assert(sys_mutex_lock(_mutex));
    all = _waiting == NUM_WAITERS;
    early = _returned > 0;
    for (int i = 0; all && i < NUM_SIGNALS; i++) {
      test_assert(sys_cond_signal(_cond));
    }
    test_assert(sys_mutex_unlock(_mutex));
    if (!all && !early) {
      sys_sleep_ms(1);
    }
  }

  sys_waitgroup_wait(_wg);
  sys_waitgroup_deinit(_wg);
  return all;
}
#endif

test_main_sys(0) {

#if !defined(SYSTEM_NAME_PICO)
  _mutex = sys_mutex_init();
  test_assert(_mutex != NULL);
  _cond = sys_cond_init();
  test_assert(_cond != NULL);

  bool signaled = false;
  for (int round = 0; round < NUM_ROUNDS && !signaled; round++) {
    signaled = _round();
  }
  test_assert(signaled);

  // Exactly as many waiters must have been genuinely signaled as there
  // were real signal() calls - no more (a phantom extra wakeup) and no
  // fewer (a lost signal).
  test_assert(sys_atomic_get(&_signaled_count) == NUM_SIGNALS);
  test_assert(sys_atomic_get(&_timed_out_count) == NUM_WAITERS - NUM_SIGNALS);

  // Probe: after that imbalanced round, the cond var must be back to a
  // clean slate - no leftover pending signal should let a fresh, unrelated
  // wait return early.
  test_assert(sys_mutex_lock(_mutex));
  uint64_t before = sys_timestamp_ms();
  bool probe_signaled = sys_cond_timedwait(_cond, _mutex, 150);
  uint64_t elapsed = sys_timestamp_ms() - before;
  test_assert(sys_mutex_unlock(_mutex));
  test_assert(!probe_signaled);
  test_assert(elapsed >= 100);

  sys_cond_deinit(_cond);
  sys_mutex_deinit(_mutex);
#endif

}

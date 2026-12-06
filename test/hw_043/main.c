#include <picofuse/hw.h>
#include <picofuse/sys.h>
#include <stdint.h>
#include <test/test.h>

// hw_poll() from any worker (#149): with the run loop on every core, each
// worker polls on each event it takes, and where there's Wi-Fi, each of SCANS
// scans is reported done once, by one worker at a time, however many poll
// when it ends. Where there's no Wi-Fi, it polls for RUN_MS.

#define RUN_MS 300u              // how long it polls for, at least
#define SCAN_TIMEOUT_MS 25000u   // for each scan
#define SCANS 5u                 // scans, one after another
#define TOKENS 4u                // poll events in the queue at once

static hw_wifi_t *_wifi;
static sys_atomic_t _done;     // scans reported done
static sys_atomic_t _in_done;  // workers reporting one at once
static sys_atomic_t _overlaps; // times it was more than one
static sys_atomic_t _started;  // scans started
static sys_atomic_t _polls;
static sys_atomic_t _stopping;
static uint64_t _start_ms;           // set before the run, and only read during it
static sys_atomic_t _scan_ms;        // when the last scan started, in ms after _start_ms

static void on_wifi(hw_wifi_t *wifi, hw_wifi_event_t event, const hw_wifi_network_t *network,
                    void *userdata) {
  (void)wifi;
  (void)userdata;
  if (event != hw_wifi_event_scan || network != NULL) {
    return;
  }
  if (sys_atomic_inc(&_in_done) > 1u) {
    sys_atomic_inc(&_overlaps);
  }
  sys_atomic_inc(&_done);
  sys_sleep_ms(1); // long enough that a second report would overlap
  sys_atomic_dec(&_in_done);
}

static void _stop(void) {
  if (sys_atomic_inc(&_stopping) == 1u) {
    sys_runloop_shutdown(0);
  }
}

// Each poll event polls, starts the next scan once the last's done, and is
// posted again until they're all done, which may fail once another worker's
// stopped the run loop
static void on_event(sys_event_t event) {
  hw_poll();
  sys_atomic_inc(&_polls);

  uint64_t now = sys_timestamp_ms();
  uint32_t elapsed = (uint32_t)(now - _start_ms);
  if (_wifi != NULL) {
    uint32_t started = sys_atomic_get(&_started);
    if (sys_atomic_get(&_done) >= started && started < SCANS) {
      // One worker starts it: the others see started's changed
      if (sys_atomic_compare_swap(&_started, &started, started + 1u)) {
        sys_atomic_set(&_scan_ms, elapsed);
        test_assert(hw_wifi_scan(_wifi));
      }
    } else if (sys_atomic_get(&_done) >= SCANS && elapsed >= RUN_MS) {
      _stop();
      return;
    } else if (elapsed > sys_atomic_get(&_scan_ms) + SCAN_TIMEOUT_MS) {
      // Another worker may start a scan after this one took the time, so it's
      // compared rather than subtracted
      _stop(); // the asserts after say which
      return;
    }
  } else if (elapsed >= RUN_MS) {
    _stop();
    return;
  }
  (void)sys_runloop_post(event);
}

test_main_hw(0) {
  sys_event_queue_t *queue = sys_event_queue_init(16);
  test_assert(queue != NULL);
  sys_atomic_init(&_done, 0);
  sys_atomic_init(&_in_done, 0);
  sys_atomic_init(&_overlaps, 0);
  sys_atomic_init(&_started, 0);
  sys_atomic_init(&_polls, 0);
  sys_atomic_init(&_stopping, 0);

  _wifi = hw_wifi_init_client(NULL);
  if (_wifi == NULL) {
    sys_printf("[hw_043] no Wi-Fi client backend: polls only\n");
  } else {
    hw_wifi_set_callback(_wifi, on_wifi, NULL);
  }

  for (uint32_t i = 0; i < TOKENS; i++) {
    test_assert(sys_event_queue_try_push(queue, (sys_event_t)(uintptr_t)(i + 1u)));
  }
  sys_atomic_init(&_scan_ms, 0);
  _start_ms = sys_timestamp_ms();
  test_assert(sys_runloop_run(0, queue, NULL, on_event, NULL, NULL) == 0);

  sys_printf("[hw_043] %u polls on %u cores: %u of %u scans done, %u reported at once\n",
             (unsigned)sys_atomic_get(&_polls), (unsigned)sys_thread_numcores(),
             (unsigned)sys_atomic_get(&_done), (unsigned)sys_atomic_get(&_started),
             (unsigned)sys_atomic_get(&_overlaps));
  test_assert(sys_atomic_get(&_polls) > 10);
  if (_wifi != NULL) {
    test_assert(sys_atomic_get(&_started) == SCANS);
    test_assert(sys_atomic_get(&_done) == SCANS);
    test_assert(sys_atomic_get(&_overlaps) == 0);
    hw_wifi_deinit(_wifi);
  }
  sys_event_queue_deinit(queue);
}

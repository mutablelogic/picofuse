#include <picofuse/hid.h>
#include <picofuse/sys.h>
#include <stdint.h>
#include <test/test.h>

// hid_poll() from any worker (#148): with the run loop on every core, each
// worker polls on each event it takes, for RUN_MS, and a device with an interval of 0,
// which is due on every poll, is never read by two workers at once; a device
// whose callbacks are main is only read on worker 0, while the others read the
// rest; and without the run loop, the caller counts as the main worker.

#define RUN_MS 300u  // how long it polls for
#define TOKENS 4u    // poll events in the queue at once

#if defined(SYSTEM_NAME_PICO)
#define _worker sys_thread_core() // a worker's pinned to its core
static void on_init(uint8_t worker_index) { test_assert(worker_index == sys_thread_core()); }
#else
static _Thread_local uint8_t _worker = 0;
static void on_init(uint8_t worker_index) { _worker = worker_index; }
#endif

static hid_t *_hid;
static sys_atomic_t _reading;      // workers in the any device's read at once
static sys_atomic_t _overlaps;     // times it was more than one
static sys_atomic_t _any_reads;
static sys_atomic_t _any_elsewhere; // the any device's reads off worker 0
static sys_atomic_t _main_reads;
static sys_atomic_t _main_elsewhere; // the main device's reads off worker 0
static sys_atomic_t _polls;
static sys_atomic_t _stopping;
static uint64_t _start_ms;

static bool on_read_any(hid_device_t *device, void *userdata) {
  (void)device;
  (void)userdata;
  if (sys_atomic_inc(&_reading) > 1u) {
    sys_atomic_inc(&_overlaps);
  }
  sys_atomic_inc(&_any_reads);
  if (_worker != 0) {
    sys_atomic_inc(&_any_elsewhere);
  }
  sys_sleep_ms(1); // long enough that other workers' polls come by
  sys_atomic_dec(&_reading);
  return false;
}

static bool on_read_main(hid_device_t *device, void *userdata) {
  (void)device;
  (void)userdata;
  sys_atomic_inc(&_main_reads);
  if (_worker != 0 || !sys_runloop_main()) {
    sys_atomic_inc(&_main_elsewhere);
  }
  return false;
}

// Each poll event polls, and is posted again until the time's up, which may
// fail once another worker's stopped the run loop
static void on_event(sys_event_t event) {
  hid_poll(_hid);
  sys_atomic_inc(&_polls);
  if (sys_timestamp_ms() - _start_ms < RUN_MS) {
    (void)sys_runloop_post(event);
  } else if (sys_atomic_inc(&_stopping) == 1u) {
    sys_runloop_shutdown(0);
  }
}

test_main_sys(0) {
  sys_event_queue_t *queue = sys_event_queue_init(16);
  test_assert(queue != NULL);
  _hid = hid_init(queue);
  test_assert(_hid != NULL);
  hid_device_t *any = hid_register(_hid, "any", 1, hid_type_other, hid_class_unknown, 0, NULL,
                                   (hid_device_callbacks_t){.read = on_read_any});
  hid_device_t *main = hid_register(_hid, "main", 2, hid_type_other, hid_class_unknown, 0, NULL,
                                    (hid_device_callbacks_t){.read = on_read_main, .main = true});
  test_assert(any != NULL && main != NULL);
  sys_atomic_init(&_reading, 0);
  sys_atomic_init(&_overlaps, 0);
  sys_atomic_init(&_any_reads, 0);
  sys_atomic_init(&_any_elsewhere, 0);
  sys_atomic_init(&_main_reads, 0);
  sys_atomic_init(&_main_elsewhere, 0);
  sys_atomic_init(&_polls, 0);
  sys_atomic_init(&_stopping, 0);

  // Without the run loop, the caller's the main worker, and reads both
  test_assert(sys_runloop_main());
  hid_poll(_hid);
  test_assert(sys_atomic_get(&_any_reads) == 1 && sys_atomic_get(&_main_reads) == 1);

  // On every core
  for (uint32_t i = 0; i < TOKENS; i++) {
    test_assert(sys_event_queue_try_push(queue, (sys_event_t)(uintptr_t)(i + 1u)));
  }
  _start_ms = sys_timestamp_ms();
  test_assert(sys_runloop_run(0, queue, on_init, on_event, NULL, NULL) == 0);
  test_assert(sys_runloop_main()); // stopped

  sys_printf("[hid_017] %u polls: any read %u times (%u off worker 0, %u at once), "
             "main %u times (%u off worker 0)\n",
             (unsigned)sys_atomic_get(&_polls), (unsigned)sys_atomic_get(&_any_reads),
             (unsigned)sys_atomic_get(&_any_elsewhere), (unsigned)sys_atomic_get(&_overlaps),
             (unsigned)sys_atomic_get(&_main_reads), (unsigned)sys_atomic_get(&_main_elsewhere));
  test_assert(sys_atomic_get(&_overlaps) == 0);
  test_assert(sys_atomic_get(&_main_elsewhere) == 0);
  test_assert(sys_atomic_get(&_main_reads) > 1);
  test_assert(sys_atomic_get(&_any_reads) > 10);
  if (sys_thread_numcores() > 1) {
    test_assert(sys_atomic_get(&_any_elsewhere) > 0);
  }

  hid_deinit(_hid);
  sys_event_queue_deinit(queue);
}

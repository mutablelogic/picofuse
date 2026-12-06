#include <hardware/platform_defs.h>
#include <pico/multicore.h>
#include <pico/stdlib.h>
#include <picofuse/sys.h>

///////////////////////////////////////////////////////////////////////////////
// GLOBALS

static sys_atomic_t _sys_thread_core1_worker_started;
static sys_atomic_t _sys_thread_core1_worker_busy;

// A thread for core 1, handed over in memory rather than the inter-core FIFO,
// which is the SDK's flash lockout's (see hw/pico/flash.c): set, then pending,
// with a __sev() to wake core 1 from its __wfe()
static sys_thread_func_t _sys_thread_core1_func;
static void *_sys_thread_core1_arg;
static volatile uint32_t _sys_thread_core1_pending;

///////////////////////////////////////////////////////////////////////////////
// FORWARD DECLARATIONS

static void _sys_thread_wrapper(void);

/** @brief Ensure that the core 1 worker is running */
static inline void _sys_thread_ensure_core1_worker(void) {
  if (sys_atomic_get(&_sys_thread_core1_worker_started) != 0) {
    return;
  }
  multicore_reset_core1();
  // https://github.com/raspberrypi/pico-feedback/issues/366 -- when the
  // preceding reset came from an OpenOCD debug probe (not power-on/BOOTSEL),
  // core1 isn't actually launchable again until some time after this call.
  sleep_ms(100);
  multicore_launch_core1(_sys_thread_wrapper);
  sys_atomic_set(&_sys_thread_core1_worker_started, 1);
}

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

/**
 * @brief Core 1's loop: runs each thread it's handed. It can be locked out from
 * the start, so core 0 can write to flash while it waits for one.
 */
static void _sys_thread_wrapper(void) {
  multicore_lockout_victim_init();
  for (;;) {
    while (__atomic_load_n(&_sys_thread_core1_pending, __ATOMIC_ACQUIRE) == 0) {
      __wfe();
    }
    sys_thread_func_t func = _sys_thread_core1_func;
    void *arg = _sys_thread_core1_arg;
    __atomic_store_n(&_sys_thread_core1_pending, 0, __ATOMIC_RELEASE);

    if (func == NULL) {
      sys_panicf("Pico thread wrapper: function pointer is NULL");
    }

    func(arg);
    sys_atomic_set(&_sys_thread_core1_worker_busy, 0);
  }
}

///////////////////////////////////////////////////////////////////////////////
// PUBLIC METHODS

/**
 * @brief Get the number of available cores on the Pico
 */
uint8_t sys_thread_numcores(void) { return (uint8_t)NUM_CORES; }

/**
 * @brief Create a new thread on any available core. Pico has only one spare
 * core (core 1), so this always targets core 1.
 */
bool sys_thread_create(sys_thread_func_t func, void *arg) {
  return sys_thread_create_on_core(func, arg, 1);
}

/**
 * @brief Create a new thread. Only supports core 1, returns false for any other
 * core or if func is NULL
 */
bool sys_thread_create_on_core(sys_thread_func_t func, void *arg,
                               uint8_t core) {
  if (func == NULL) {
    return false;
  }

  if (sys_thread_core() != 0) {
    return false;
  }

  if (core >= sys_thread_numcores()) {
    return false;
  }

  switch (core) {
  case 0:
    return false;
  case 1: {
    if (sys_atomic_get(&_sys_thread_core1_worker_busy) != 0) {
      return false;
    }

    _sys_thread_ensure_core1_worker();
    sys_atomic_set(&_sys_thread_core1_worker_busy, 1);

    // It's idle, so it's taken the last one: the slot's free
    _sys_thread_core1_func = func;
    _sys_thread_core1_arg = arg;
    __atomic_store_n(&_sys_thread_core1_pending, 1, __ATOMIC_RELEASE);
    __sev();
    return true;
  }
  default:
    return false;
  }
}

/**
 * @brief Get the current core number
 */
uint8_t sys_thread_core(void) { return (uint8_t)get_core_num(); }

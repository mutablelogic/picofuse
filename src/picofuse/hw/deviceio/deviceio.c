#include "private.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

// This pool is raced from two physical cores at once on Pico - see the
// note on _hw_deviceio_alloc_handle() and hw_deviceio_deinit() - but
// host platforms need this too: Linux/Darwin both support real
// multi-threaded callers (e.g. two concurrent hw_i2c_init_device()/
// hw_spi_init_device() calls from different threads), so an unlocked
// scan there has exactly the same claim-the-same-slot-twice race, just
// without a second CPU core to make it easy to hit. Same fix as
// sys/iostream/iostream.c's own pool for the identical reason.
#ifdef SYSTEM_NAME_PICO
#include "../../sys/pico/sync.h"
#include <hardware/sync.h>
#include <pico/platform.h>
#define _HW_DEVICEIO_LOCK() _sys_sync_pool_lock()
#define _HW_DEVICEIO_UNLOCK() _sys_sync_pool_unlock()
#else
#include <pthread.h>
static pthread_mutex_t _hw_deviceio_lock = PTHREAD_MUTEX_INITIALIZER;

// Signalled when a transfer in the background finishes, under the lock
static pthread_cond_t _hw_deviceio_idle = PTHREAD_COND_INITIALIZER;
#define _HW_DEVICEIO_LOCK() pthread_mutex_lock(&_hw_deviceio_lock)
#define _HW_DEVICEIO_UNLOCK() pthread_mutex_unlock(&_hw_deviceio_lock)
#endif

///////////////////////////////////////////////////////////////////////////////
// TYPES

/**
 * @brief Device I/O handle.
 *
 * Deliberately private to this file - a backend never sees this layout,
 * only the `ops` it handed to `_hw_deviceio_alloc_handle()` and the
 * embedded `context` scratch buffer it gets back via
 * `_hw_deviceio_context()`. Embedding the context here, rather than each
 * backend keeping its own separate pool of per-device structs alongside
 * this one, means there's only ever one pool (this one) to get cross-core
 * allocation safety right for - see _hw_deviceio_alloc().
 */
struct hw_deviceio_t {
  const hw_deviceio_ops_t *ops;
  hw_deviceio_bus_t bus;

  // hw_deviceio_lock(): who holds it, how many times, and whether a transfer
  // in the background, started by the holder, is a chain its callbacks can
  // continue. Under _HW_DEVICEIO_LOCK().
  unsigned depth;
  bool chain;
#ifdef SYSTEM_NAME_PICO
  uint8_t owner; // a core
#else
  pthread_t owner;
#endif

#ifndef SYSTEM_NAME_PICO
  // A transfer in the background on a host, for a backend without one of its
  // own, which a thread runs with the backend's xfr - guarded by the lock
  bool busy;
  unsigned calling; // callbacks running, which deinitializing waits for, as a
                    // chained transfer's can start before the last returns
  bool closing; // once it's being deinitialized, when none can start
  void *data;
  size_t tx;
  size_t rx;
  hw_deviceio_callback_t callback;
  void *userdata;
#endif
  _Alignas(max_align_t) uint8_t context[HW_DEVICEIO_CONTEXT_SIZE];
};

///////////////////////////////////////////////////////////////////////////////
// GLOBALS

static hw_deviceio_t _hw_deviceio_pool[HW_DEVICEIO_CAPACITY] = {0};

///////////////////////////////////////////////////////////////////////////////
// FORWARD DECLARATIONS

/** @brief A handle only counts as usable once init has actually bound it to
 * a backend, by whichever hw_*_init() built it. */
static inline bool _hw_deviceio_valid(const hw_deviceio_t *device) {
  return device != NULL && device->ops != NULL;
}

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS (see private.h)

/** @brief Claims a free slot from the static instance pool, or NULL if
 * every slot is already in use. A slot is free when its `ops` field is
 * NULL - hw_deviceio_deinit() clears it back to NULL on release.
 *
 * Must be called with _HW_DEVICEIO_LOCK() held, and the caller must set
 * `ops` before releasing it - marking the slot used is what closes the
 * window a concurrent caller on the other core could otherwise see the
 * same slot as still free (see hw/pico/dma.c's _hw_dma_fifo_alloc(), which
 * had exactly this bug: the slot wasn't marked used until several lines
 * after the scan that found it, long enough for the other core to pick
 * the same one). */
static inline hw_deviceio_t *_hw_deviceio_alloc(void) {
  for (size_t i = 0; i < HW_DEVICEIO_CAPACITY; i++) {
    if (_hw_deviceio_pool[i].ops == NULL) {
      return &_hw_deviceio_pool[i];
    }
  }
  return NULL;
}

hw_deviceio_t *_hw_deviceio_alloc_handle(const hw_deviceio_ops_t *ops,
                                         hw_deviceio_bus_t bus) {
  if (ops == NULL) {
    return NULL;
  }

  _HW_DEVICEIO_LOCK();
  hw_deviceio_t *device = _hw_deviceio_alloc();
  if (device != NULL) {
    memset(device->context, 0, sizeof(device->context));
#ifndef SYSTEM_NAME_PICO
    device->busy = false;
    device->calling = 0;
    device->closing = false;
#endif
    device->depth = 0;
    device->chain = false;
    device->bus = bus;
    device->ops = ops;
  }
  _HW_DEVICEIO_UNLOCK();
  return device;
}

void *_hw_deviceio_context(const hw_deviceio_t *device) {
  return _hw_deviceio_valid(device) ? (void *)device->context : NULL;
}

const hw_deviceio_ops_t *_hw_deviceio_ops(const hw_deviceio_t *device) {
  return device != NULL ? device->ops : NULL;
}

#ifndef SYSTEM_NAME_PICO
// The device whose transfer's callback this thread is running, if any
static _Thread_local hw_deviceio_t *_hw_deviceio_calling = NULL;

// Whether the caller can use the device, under _HW_DEVICEIO_LOCK(): it isn't
// locked, the caller holds it, or it's a callback continuing the holder's chain
static bool _hw_deviceio_mine(const hw_deviceio_t *device) {
  return device->depth == 0 || pthread_equal(device->owner, pthread_self()) ||
         (device->chain && _hw_deviceio_calling == device);
}

// Claims the device for a blocking call, waiting for a transfer which is
// running, and for anyone else's lock, so nothing else starts until it's
// released. False if it's closing.
static bool _hw_deviceio_claim(hw_deviceio_t *device) {
  _HW_DEVICEIO_LOCK();
  while ((device->busy || !_hw_deviceio_mine(device)) && !device->closing) {
    pthread_cond_wait(&_hw_deviceio_idle, &_hw_deviceio_lock);
  }
  bool claimed = !device->closing;
  if (claimed) {
    device->busy = true;
  }
  _HW_DEVICEIO_UNLOCK();
  return claimed;
}

static void _hw_deviceio_release(hw_deviceio_t *device) {
  _HW_DEVICEIO_LOCK();
  device->busy = false;
  pthread_cond_broadcast(&_hw_deviceio_idle);
  _HW_DEVICEIO_UNLOCK();
}

// Stops transfers starting in the background, and waits for one which is
// running, and its callback, to finish, before the device is deinitialized
static void _hw_deviceio_quiesce(hw_deviceio_t *device) {
  _HW_DEVICEIO_LOCK();
  device->closing = true;
  while (device->busy || device->calling) {
    pthread_cond_wait(&_hw_deviceio_idle, &_hw_deviceio_lock);
  }
  _HW_DEVICEIO_UNLOCK();
}

// Runs a transfer in the background with the backend's blocking xfr, and calls
// its callback once the device is free again, so it can start the next
static void *_hw_deviceio_worker(void *arg) {
  hw_deviceio_t *device = arg;
  _HW_DEVICEIO_LOCK();
  void *data = device->data;
  size_t tx = device->tx, rx = device->rx;
  hw_deviceio_callback_t callback = device->callback;
  void *userdata = device->userdata;
  _HW_DEVICEIO_UNLOCK();

  size_t transferred = device->ops->xfr(device, data, tx, rx, 0);

  _HW_DEVICEIO_LOCK();
  device->busy = false;
  device->calling++;
  pthread_cond_broadcast(&_hw_deviceio_idle);
  _HW_DEVICEIO_UNLOCK();

  // The device can be used again from here, unless it's closing, and the
  // callback can continue a chain the holder of its lock started
  _hw_deviceio_calling = device;
  callback(device, transferred, userdata);
  _hw_deviceio_calling = NULL;
  _HW_DEVICEIO_LOCK();
  device->calling--;
  pthread_cond_broadcast(&_hw_deviceio_idle);
  _HW_DEVICEIO_UNLOCK();
  return NULL;
}

// Starts one, on a thread of its own, unless one is already running
static bool _hw_deviceio_xfr_thread(hw_deviceio_t *device, void *data, size_t tx,
                                    size_t rx, hw_deviceio_callback_t callback,
                                    void *userdata) {
  _HW_DEVICEIO_LOCK();
  if (device->busy || device->closing) {
    _HW_DEVICEIO_UNLOCK();
    return false;
  }
  device->busy = true;
  device->data = data;
  device->tx = tx;
  device->rx = rx;
  device->callback = callback;
  device->userdata = userdata;
  _HW_DEVICEIO_UNLOCK();

  pthread_t thread;
  pthread_attr_t attr;
  bool started = false;
  if (pthread_attr_init(&attr) == 0) {
    started = pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED) == 0 &&
              pthread_create(&thread, &attr, _hw_deviceio_worker, device) == 0;
    pthread_attr_destroy(&attr);
  }
  if (!started) {
    _HW_DEVICEIO_LOCK();
    device->busy = false;
    pthread_cond_broadcast(&_hw_deviceio_idle);
    _HW_DEVICEIO_UNLOCK();
  }
  return started;
}
#else
// Whether the caller can use the device, under _HW_DEVICEIO_LOCK(): it isn't
// locked, the caller's core holds it (not in an interrupt), or it's a
// transfer's callback, in an interrupt, continuing the holder's chain
static bool _hw_deviceio_mine(const hw_deviceio_t *device) {
  if (device->depth == 0) {
    return true;
  }
  return __get_current_exception() != 0 ? device->chain
                                        : device->owner == get_core_num();
}

// On a Pico, a backend claims the bus itself: this waits for anyone else's
// lock, or fails in an interrupt, which can't wait
static bool _hw_deviceio_claim(hw_deviceio_t *device) {
  bool irq = __get_current_exception() != 0;
  while (true) {
    _HW_DEVICEIO_LOCK();
    bool mine = _hw_deviceio_mine(device);
    _HW_DEVICEIO_UNLOCK();
    if (mine) {
      return true;
    }
    if (irq) {
      return false;
    }
    tight_loop_contents();
  }
}
static inline void _hw_deviceio_release(hw_deviceio_t *device) { (void)device; }
static inline void _hw_deviceio_quiesce(hw_deviceio_t *device) { (void)device; }
#endif

///////////////////////////////////////////////////////////////////////////////
// PUBLIC METHODS

hw_deviceio_bus_t hw_deviceio_bus(const hw_deviceio_t *device) {
  return _hw_deviceio_valid(device) ? device->bus : hw_deviceio_i2c;
}

bool hw_deviceio_lock(hw_deviceio_t *device) {
  if (!_hw_deviceio_valid(device)) {
    return false;
  }
#ifdef SYSTEM_NAME_PICO
  if (__get_current_exception() != 0) {
    return false; // an interrupt can't wait, or hold it
  }
  uint8_t me = (uint8_t)get_core_num();
  bool first;
  while (true) {
    _HW_DEVICEIO_LOCK();
    bool free = device->depth == 0 || device->owner == me;
    if (free) {
      first = device->depth++ == 0;
      device->owner = me;
    }
    _HW_DEVICEIO_UNLOCK();
    if (free) {
      break;
    }
    tight_loop_contents();
  }
  // Locked, once a transfer in the background has finished
  if (first && device->ops->wait != NULL) {
    device->ops->wait(device);
  }
#else
  pthread_t me = pthread_self();
  _HW_DEVICEIO_LOCK();
  while (device->depth > 0 && !pthread_equal(device->owner, me)) {
    pthread_cond_wait(&_hw_deviceio_idle, &_hw_deviceio_lock);
  }
  bool first = device->depth++ == 0;
  device->owner = me;
  // Locked, once a transfer in the background has finished
  while (first && device->busy) {
    pthread_cond_wait(&_hw_deviceio_idle, &_hw_deviceio_lock);
  }
  _HW_DEVICEIO_UNLOCK();
  if (first && device->ops->wait != NULL) {
    device->ops->wait(device);
  }
#endif
  return true;
}

void hw_deviceio_unlock(hw_deviceio_t *device) {
  if (!_hw_deviceio_valid(device)) {
    return;
  }
#ifdef SYSTEM_NAME_PICO
  bool holder = __get_current_exception() == 0 && device->owner == get_core_num();
#else
  bool holder = pthread_equal(device->owner, pthread_self());
#endif
  _HW_DEVICEIO_LOCK();
  if (device->depth > 0 && holder && --device->depth == 0) {
    device->chain = false;
#ifndef SYSTEM_NAME_PICO
    pthread_cond_broadcast(&_hw_deviceio_idle);
#endif
  }
  _HW_DEVICEIO_UNLOCK();
}

void hw_deviceio_deinit(hw_deviceio_t *device) {
  if (!_hw_deviceio_valid(device)) {
    return;
  }
  _hw_deviceio_quiesce(device);
  if (device->ops->deinit != NULL) {
    device->ops->deinit(device);
  }
  // Releases the pool slot back to _hw_deviceio_alloc() - locked against
  // the other core concurrently scanning/claiming a slot (see
  // _hw_deviceio_alloc_handle()). ops is what marks the slot free; the
  // context buffer is left as-is, since _hw_deviceio_alloc_handle() zeroes
  // it fresh for whichever backend claims the slot next.
  _HW_DEVICEIO_LOCK();
  device->ops = NULL;
  _HW_DEVICEIO_UNLOCK();
}

bool hw_deviceio_xfr_async(hw_deviceio_t *device, void *data, size_t tx, size_t rx,
                           hw_deviceio_callback_t callback, void *userdata) {
  if (!_hw_deviceio_valid(device) || (tx == 0 && rx == 0) || data == NULL ||
      callback == NULL) {
    return false;
  }

  // Not while someone else holds the device; and the holder's is a chain, its
  // callbacks continuing it
  _HW_DEVICEIO_LOCK();
  bool mine = _hw_deviceio_mine(device);
  if (mine && device->depth > 0) {
    device->chain = true;
  }
  _HW_DEVICEIO_UNLOCK();
  if (!mine) {
    return false;
  }

  if (device->ops->xfr_async != NULL) {
    return device->ops->xfr_async(device, data, tx, rx, callback, userdata);
  }
#ifndef SYSTEM_NAME_PICO
  // On a host, any backend with a blocking xfr, on a thread
  if (device->ops->xfr != NULL) {
    return _hw_deviceio_xfr_thread(device, data, tx, rx, callback, userdata);
  }
#endif
  return false;
}

size_t hw_deviceio_xfr(hw_deviceio_t *device, void *data, size_t tx, size_t rx,
                       uint32_t timeout_ms) {
  if (!_hw_deviceio_valid(device) || device->ops->xfr == NULL) {
    return 0;
  }
  if (!_hw_deviceio_claim(device)) {
    return 0;
  }
  size_t transferred = device->ops->xfr(device, data, tx, rx, timeout_ms);
  _hw_deviceio_release(device);
  return transferred;
}

bool hw_spi_set_config(hw_deviceio_t *device, uint32_t baud_rate,
                       const hw_spi_config_t *config) {
  if (!_hw_deviceio_valid(device) || device->ops->set_config == NULL || baud_rate == 0) {
    return false;
  }
  if (!_hw_deviceio_claim(device)) {
    return false;
  }
  bool ok = device->ops->set_config(device, baud_rate, config);
  _hw_deviceio_release(device);
  return ok;
}

size_t hw_deviceio_read_reg(hw_deviceio_t *device, uint8_t reg, void *data,
                            size_t len, uint32_t timeout_ms) {
  if (!_hw_deviceio_valid(device) || device->ops->read_reg == NULL) {
    return 0;
  }
  if (!_hw_deviceio_claim(device)) {
    return 0;
  }
  size_t read = device->ops->read_reg(device, reg, data, len, timeout_ms);
  _hw_deviceio_release(device);
  return read;
}

size_t hw_deviceio_write_reg(hw_deviceio_t *device, uint8_t reg,
                             const void *data, size_t len,
                             uint32_t timeout_ms) {
  if (!_hw_deviceio_valid(device) || device->ops->write_reg == NULL) {
    return 0;
  }
  if (!_hw_deviceio_claim(device)) {
    return 0;
  }
  size_t written = device->ops->write_reg(device, reg, data, len, timeout_ms);
  _hw_deviceio_release(device);
  return written;
}

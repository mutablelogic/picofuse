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

  // hw_deviceio_lock(): the thread (on a Pico, the core) which holds it, and
  // how many times; and whether the transfers in the background are the
  // holder's chain, which holds it too, until a callback returns without
  // starting the next. Under _HW_DEVICEIO_LOCK().
  unsigned depth;
  bool chain;
  bool held; // what the backend's hold op was last told

#ifdef SYSTEM_NAME_PICO
  uint8_t owner;    // a core
  unsigned running; // blocking calls running, which locking waits for
#else
  pthread_t owner;
#endif

  // Transfers in the background, from starting until their callbacks return,
  // which locking waits for; whether one's started and its callback not yet
  // called; and that callback, which _hw_deviceio_called() calls
  unsigned pending;
  bool queued;
  hw_deviceio_callback_t callback;
  void *userdata;

#ifndef SYSTEM_NAME_PICO
  // A blocking call, or a transfer in the background, which a thread runs with
  // the backend's xfr, for a backend without one of its own
  bool busy;
  bool closing; // once it's being deinitialized, when none can start
  void *data;
  size_t tx;
  size_t rx;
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
    device->closing = false;
#else
    device->running = 0;
#endif
    device->depth = 0;
    device->chain = false;
    device->held = false;
    device->pending = 0;
    device->queued = false;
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

///////////////////////////////////////////////////////////////////////////////
// THE LOCK, AND CALLBACKS
//
// A device is held by the thread (on a Pico, the core) which locked it, and by
// its chain: the transfers in the background it started while it held it, and
// those their callbacks start, until one returns without starting the next.
// Locking waits until no one holds it, and nothing's running, so a callback
// running while it's held is the chain's.

#ifdef SYSTEM_NAME_PICO
// The device whose transfer's callback each core is running, and in which
// interrupt, so another interrupt which comes in on top isn't taken for it
typedef struct {
  hw_deviceio_t *device;
  uint32_t exception;
} _hw_deviceio_calling_t;
static _hw_deviceio_calling_t _hw_deviceio_calling[NUM_CORES];

static bool _hw_deviceio_called_back(const hw_deviceio_t *device) {
  const _hw_deviceio_calling_t *calling = &_hw_deviceio_calling[get_core_num()];
  return calling->device == device && calling->exception == __get_current_exception();
}

// Whether the caller's the thread which holds it: on its core, not in an
// interrupt
static bool _hw_deviceio_holder(const hw_deviceio_t *device) {
  return device->depth > 0 && __get_current_exception() == 0 &&
         device->owner == get_core_num();
}

#define _HW_DEVICEIO_RUNNING(device) ((device)->running > 0)
#define _HW_DEVICEIO_BROADCAST()
#else
// The device whose transfer's callback this thread is running
static _Thread_local hw_deviceio_t *_hw_deviceio_calling = NULL;

static bool _hw_deviceio_called_back(const hw_deviceio_t *device) {
  return _hw_deviceio_calling == device;
}

static bool _hw_deviceio_holder(const hw_deviceio_t *device) {
  return device->depth > 0 && pthread_equal(device->owner, pthread_self());
}

#define _HW_DEVICEIO_RUNNING(device) ((device)->busy)
#define _HW_DEVICEIO_BROADCAST() pthread_cond_broadcast(&_hw_deviceio_idle)
#endif

// Whether the caller can use the device, under _HW_DEVICEIO_LOCK(): no one
// holds it, the caller does, or it's a callback in the holder's chain
static bool _hw_deviceio_mine(const hw_deviceio_t *device) {
  if (device->chain && _hw_deviceio_called_back(device)) {
    return true;
  }
  return device->depth > 0 ? _hw_deviceio_holder(device) : !device->chain;
}

// Whether the caller can take the lock, under _HW_DEVICEIO_LOCK(): it holds
// it already, or no one does, and nothing's running
static bool _hw_deviceio_free(const hw_deviceio_t *device) {
  if (device->depth > 0) {
    return _hw_deviceio_holder(device);
  }
  return !device->chain && device->pending == 0 && !_HW_DEVICEIO_RUNNING(device);
}

// A transfer in the background which has finished, or didn't start, under
// _HW_DEVICEIO_LOCK(): the chain ends with the last
// Tells the backend, under _HW_DEVICEIO_LOCK(), when the device becomes held,
// by a lock or the holder's chain, and when it's let go of by both: after
// the last unlock, or the chain's last callback, whichever's later
static void _hw_deviceio_hold(hw_deviceio_t *device) {
  bool held = device->depth > 0 || device->chain;
  if (held != device->held && device->ops->hold != NULL) {
    device->held = held;
    device->ops->hold(device, held);
  }
}

static void _hw_deviceio_done(hw_deviceio_t *device) {
  if (--device->pending == 0) {
    device->chain = false;
  }
  _hw_deviceio_hold(device);
  _HW_DEVICEIO_BROADCAST();
}

// Every transfer's callback, in the background, which calls the caller's,
// marked as this device's, so it can continue a chain
static void _hw_deviceio_called(hw_deviceio_t *device, size_t transferred, void *unused) {
  (void)unused;
  _HW_DEVICEIO_LOCK();
  hw_deviceio_callback_t callback = device->callback;
  void *userdata = device->userdata;
  device->queued = false;
  _HW_DEVICEIO_UNLOCK();

#ifdef SYSTEM_NAME_PICO
  _hw_deviceio_calling_t *calling = &_hw_deviceio_calling[get_core_num()];
  _hw_deviceio_calling_t outer = *calling;
  calling->device = device;
  calling->exception = __get_current_exception();
  callback(device, transferred, userdata);
  *calling = outer;
#else
  hw_deviceio_t *outer = _hw_deviceio_calling;
  _hw_deviceio_calling = device;
  callback(device, transferred, userdata);
  _hw_deviceio_calling = outer;
#endif

  _HW_DEVICEIO_LOCK();
  _hw_deviceio_done(device);
  _HW_DEVICEIO_UNLOCK();
}

#ifndef SYSTEM_NAME_PICO
// Claims the device for a blocking call, waiting for one which is running,
// and for anyone else's lock, so nothing else starts until it's released.
// False if it's closing.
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
  while (device->busy || device->pending > 0) {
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
  _HW_DEVICEIO_UNLOCK();

  size_t transferred = device->ops->xfr(device, data, tx, rx, 0);

  _HW_DEVICEIO_LOCK();
  device->busy = false;
  pthread_cond_broadcast(&_hw_deviceio_idle);
  _HW_DEVICEIO_UNLOCK();
  _hw_deviceio_called(device, transferred, NULL);
  return NULL;
}

// Starts one, on a thread of its own, once a blocking call which is running
// finishes, so a chain isn't broken by one coming between its transfers.
// Another in the background can't be running: it's refused before this, until
// its callback's called.
static bool _hw_deviceio_xfr_thread(hw_deviceio_t *device, void *data, size_t tx,
                                    size_t rx) {
  _HW_DEVICEIO_LOCK();
  while (device->busy && !device->closing) {
    pthread_cond_wait(&_hw_deviceio_idle, &_hw_deviceio_lock);
  }
  if (device->closing) {
    _HW_DEVICEIO_UNLOCK();
    return false;
  }
  device->busy = true;
  device->data = data;
  device->tx = tx;
  device->rx = rx;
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
// On a Pico, a backend claims the bus itself: this waits for anyone else's
// lock, or fails in an interrupt, which can't wait, and counts the call as
// running, until it's released, which locking waits for
static bool _hw_deviceio_claim(hw_deviceio_t *device) {
  bool irq = __get_current_exception() != 0;
  while (true) {
    _HW_DEVICEIO_LOCK();
    bool mine = _hw_deviceio_mine(device);
    if (mine) {
      device->running++;
    }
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

static void _hw_deviceio_release(hw_deviceio_t *device) {
  _HW_DEVICEIO_LOCK();
  device->running--;
  _HW_DEVICEIO_UNLOCK();
}

// The backend waits for a transfer, and its callback, as it deinitializes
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
  while (true) {
    _HW_DEVICEIO_LOCK();
    bool free = _hw_deviceio_free(device);
    if (free) {
      device->depth++;
      device->owner = me;
      _hw_deviceio_hold(device);
    }
    _HW_DEVICEIO_UNLOCK();
    if (free) {
      return true;
    }
    tight_loop_contents();
  }
#else
  _HW_DEVICEIO_LOCK();
  // A callback can't wait for its own chain, or itself
  bool can = !_hw_deviceio_called_back(device);
  while (can && !_hw_deviceio_free(device)) {
    pthread_cond_wait(&_hw_deviceio_idle, &_hw_deviceio_lock);
  }
  if (can) {
    device->depth++;
    device->owner = pthread_self();
    _hw_deviceio_hold(device);
  }
  _HW_DEVICEIO_UNLOCK();
  return can;
#endif
}

void hw_deviceio_unlock(hw_deviceio_t *device) {
  if (!_hw_deviceio_valid(device)) {
    return;
  }
  _HW_DEVICEIO_LOCK();
  if (_hw_deviceio_holder(device) && --device->depth == 0) {
    _hw_deviceio_hold(device); // unless its chain's still running
    _HW_DEVICEIO_BROADCAST();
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
  bool backend = device->ops->xfr_async != NULL;
#ifdef SYSTEM_NAME_PICO
  if (!backend) {
    return false;
  }
#else
  // On a host, any backend with a blocking xfr, on a thread
  if (!backend && device->ops->xfr == NULL) {
    return false;
  }
#endif

  // Not while someone else holds the device, or before the last one's callback
  // is called; and while it's held, it's the holder's chain. Counted from here,
  // so locking waits for it.
  _HW_DEVICEIO_LOCK();
  bool admitted = _hw_deviceio_mine(device) && !device->queued;
#ifndef SYSTEM_NAME_PICO
  admitted = admitted && !device->closing;
#endif
  if (admitted) {
    device->chain = device->depth > 0 || device->chain;
    device->pending++;
    device->queued = true;
    device->callback = callback;
    device->userdata = userdata;
  }
  _HW_DEVICEIO_UNLOCK();
  if (!admitted) {
    return false;
  }

#ifdef SYSTEM_NAME_PICO
  bool started = device->ops->xfr_async(device, data, tx, rx, _hw_deviceio_called, NULL);
#else
  bool started = backend
                     ? device->ops->xfr_async(device, data, tx, rx, _hw_deviceio_called, NULL)
                     : _hw_deviceio_xfr_thread(device, data, tx, rx);
#endif
  if (!started) {
    _HW_DEVICEIO_LOCK();
    device->queued = false;
    _hw_deviceio_done(device);
    _HW_DEVICEIO_UNLOCK();
  }
  return started;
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

#include "../../src/picofuse/hw/deviceio/private.h"
#include <picofuse/hw.h>
#include <picofuse/sys.h>
#include <pthread.h>
#include <string.h>
#include <test/test.h>

// hw_deviceio_lock() against a device which logs each transfer's tag, its first
// byte, and takes as long as its second says: the holder's transfers aren't
// interleaved with anyone else's, which wait, or fail in the background; it's
// recursive; a holder's transfer in the background is a chain its callbacks can
// continue, which holds it after the holder lets go, until it ends; locking
// waits for one in the background, and its callback; a callback can't lock it;
// and only the holder can unlock it. Hosts only.

///////////////////////////////////////////////////////////////////////////////
// THE DEVICE

static pthread_mutex_t _mutex = PTHREAD_MUTEX_INITIALIZER;
static char _log[64];
static size_t _logged = 0;
static volatile int _finished = 0; // transfers

static size_t _xfr(hw_deviceio_t *device, void *data, size_t tx, size_t rx, uint32_t timeout_ms) {
  (void)device;
  (void)timeout_ms;
  uint8_t *bytes = data;
  pthread_mutex_lock(&_mutex);
  if (_logged < sizeof(_log) - 1) {
    _log[_logged++] = (char)bytes[0];
  }
  pthread_mutex_unlock(&_mutex);
  sys_sleep_ms(bytes[1]);
  _finished++;
  return tx + rx;
}

// What the backend's told of being held ('H') and let go of ('R')
static char _holds[16];
static size_t _held = 0;
static void _hold(hw_deviceio_t *device, bool held) {
  (void)device;
  pthread_mutex_lock(&_mutex);
  if (_held < sizeof(_holds) - 1) {
    _holds[_held++] = held ? 'H' : 'R';
    _holds[_held] = '\0';
  }
  pthread_mutex_unlock(&_mutex);
}

static bool _held_as(const char *want) {
  pthread_mutex_lock(&_mutex);
  bool same = strcmp(_holds, want) == 0;
  if (!same) {
    sys_printf("[hw_039] held \"%s\", not \"%s\"\n", _holds, want);
  }
  _held = 0;
  _holds[0] = '\0';
  pthread_mutex_unlock(&_mutex);
  return same;
}

static const hw_deviceio_ops_t _ops = {.xfr = _xfr, .hold = _hold};

static void _clear(void) {
  pthread_mutex_lock(&_mutex);
  memset(_log, 0, sizeof(_log));
  _logged = 0;
  pthread_mutex_unlock(&_mutex);
}

static bool _logged_as(const char *want) {
  pthread_mutex_lock(&_mutex);
  bool same = strcmp(_log, want) == 0;
  if (!same) {
    sys_printf("[hw_039] logged \"%s\", not \"%s\"\n", _log, want);
  }
  pthread_mutex_unlock(&_mutex);
  return same;
}

static size_t _send(hw_deviceio_t *device, char tag, uint8_t ms) {
  uint8_t bytes[2] = {(uint8_t)tag, ms};
  return hw_deviceio_xfr(device, bytes, sizeof(bytes), 0, 0);
}

///////////////////////////////////////////////////////////////////////////////
// ANOTHER THREAD

static hw_deviceio_t *_device;
static volatile bool _sent = false;

// Sends 'b', as soon as it can
static void *_other(void *arg) {
  (void)arg;
  _sent = _send(_device, 'b', 0) == 2;
  return NULL;
}

// Tries a transfer in the background, and an unlock, which does nothing
static volatile bool _async = true;
static void _ignore(hw_deviceio_t *device, size_t transferred, void *userdata) {
  (void)device;
  (void)transferred;
  (void)userdata;
}
static uint8_t _bg[2] = {'x', 0};
static void *_intruder(void *arg) {
  (void)arg;
  hw_deviceio_unlock(_device);
  _async = hw_deviceio_xfr_async(_device, _bg, 2, 0, _ignore, NULL);
  return NULL;
}

///////////////////////////////////////////////////////////////////////////////
// A CHAIN

static uint8_t _links[3][2] = {{'1', 5}, {'2', 5}, {'3', 5}};
static volatile int _link = 0;
static bool _chained = false; // set by a callback, so atomic

static void _next(hw_deviceio_t *device, size_t transferred, void *userdata) {
  (void)userdata;
  test_assert(transferred == 2);
  if (++_link < 3) {
    test_assert(hw_deviceio_xfr_async(device, _links[_link], 2, 0, _next, NULL));
  } else {
    test_assert(!hw_deviceio_lock(device)); // it can't wait for itself
    hw_deviceio_unlock(device);             // or let go of it
    __atomic_store_n(&_chained, true, __ATOMIC_RELEASE);
  }
}

// A callback which takes a while to return
static bool _returned = false; // set by a callback, so atomic
static void _slow(hw_deviceio_t *device, size_t transferred, void *userdata) {
  (void)device;
  (void)transferred;
  (void)userdata;
  sys_sleep_ms(30);
  __atomic_store_n(&_returned, true, __ATOMIC_RELEASE);
}

///////////////////////////////////////////////////////////////////////////////
// TESTS

test_main_sys(0) {
  _device = _hw_deviceio_alloc_handle(&_ops, hw_deviceio_spi);
  test_assert(_device != NULL);
  test_assert(!hw_deviceio_lock(NULL));
  hw_deviceio_unlock(NULL);

  // Held, recursively: another thread's transfer waits until it's let go of
  _clear();
  test_assert(hw_deviceio_lock(_device));
  test_assert(hw_deviceio_lock(_device));
  pthread_t thread;
  test_assert(pthread_create(&thread, NULL, _other, NULL) == 0);
  test_assert(_send(_device, 'A', 0) == 2);
  sys_sleep_ms(20); // when the other thread would get in
  test_assert(_send(_device, 'A', 0) == 2);
  hw_deviceio_unlock(_device);
  sys_sleep_ms(20);
  test_assert(_send(_device, 'A', 0) == 2);
  test_assert(!_sent);
  hw_deviceio_unlock(_device);
  pthread_join(thread, NULL);
  test_assert(_sent && _logged_as("AAAb"));
  sys_printf("[hw_039] held recursively, and another thread waits\n");

  // Someone else's transfer in the background fails, and their unlock does
  // nothing
  _clear();
  test_assert(hw_deviceio_lock(_device));
  test_assert(pthread_create(&thread, NULL, _intruder, NULL) == 0);
  pthread_join(thread, NULL);
  test_assert(!_async);
  test_assert(_send(_device, 'A', 0) == 2 && _logged_as("A"));
  hw_deviceio_unlock(_device);
  sys_printf("[hw_039] not someone else's, in the background or to unlock\n");

  // The holder's in the background is a chain, which its callbacks continue,
  // and another thread's waits until it's let go of, after the chain
  _clear();
  _sent = false;
  test_assert(hw_deviceio_lock(_device));
  test_assert(hw_deviceio_xfr_async(_device, _links[0], 2, 0, _next, NULL));
  test_assert(pthread_create(&thread, NULL, _other, NULL) == 0);
  while (!__atomic_load_n(&_chained, __ATOMIC_ACQUIRE)) {
    sys_sleep_ms(1);
  }
  sys_sleep_ms(20);
  test_assert(!_sent);
  hw_deviceio_unlock(_device);
  pthread_join(thread, NULL);
  test_assert(_sent && _logged_as("123b"));
  sys_printf("[hw_039] a chain, continued by its callbacks\n");

  // Let go of while its chain's running: the chain holds it until it ends, so
  // even the same thread waits; and the backend's told it's let go of once
  // the chain's ended, not as it's unlocked, which doesn't wait
  _clear();
  _link = 0;
  __atomic_store_n(&_chained, false, __ATOMIC_RELAXED);
  _held_as(_holds); // forget what's gone before
  test_assert(hw_deviceio_lock(_device));
  test_assert(hw_deviceio_xfr_async(_device, _links[0], 2, 0, _next, NULL));
  uint64_t start = sys_timestamp_ms();
  hw_deviceio_unlock(_device);
  test_assert(sys_timestamp_ms() - start < 5);
  test_assert(!__atomic_load_n(&_chained, __ATOMIC_ACQUIRE) && _held_as("H"));
  test_assert(hw_deviceio_lock(_device));
  test_assert(__atomic_load_n(&_chained, __ATOMIC_ACQUIRE));
  test_assert(_send(_device, 'A', 0) == 2);
  hw_deviceio_unlock(_device);
  test_assert(_logged_as("123A") && _held_as("RHR"));
  sys_printf("[hw_039] a chain holds it, once it's let go of\n");

  // Locking waits for a callback to return
  _clear();
  test_assert(hw_deviceio_xfr_async(_device, _bg, 2, 0, _slow, NULL));
  sys_sleep_ms(5); // sent, and in its callback
  test_assert(hw_deviceio_lock(_device));
  test_assert(__atomic_load_n(&_returned, __ATOMIC_ACQUIRE));
  hw_deviceio_unlock(_device);
  sys_printf("[hw_039] locking waits for a callback\n");

  // Locking waits for someone else's transfer in the background to finish
  _clear();
  static uint8_t slow[2] = {'s', 50};
  int finished = _finished;
  test_assert(hw_deviceio_xfr_async(_device, slow, 2, 0, _ignore, NULL));
  test_assert(hw_deviceio_lock(_device));
  test_assert(_finished == finished + 1);
  test_assert(_send(_device, 'A', 0) == 2);
  hw_deviceio_unlock(_device);
  test_assert(_logged_as("sA"));
  sys_printf("[hw_039] locking waits for a transfer in the background\n");

  // Unlocked, anyone's in the background works again
  _clear();
  test_assert(pthread_create(&thread, NULL, _intruder, NULL) == 0);
  pthread_join(thread, NULL);
  test_assert(_async);
  test_assert(_send(_device, 'A', 0) == 2); // after 'x', which it waits for
  test_assert(_logged_as("xA"));

  hw_deviceio_deinit(_device);
}

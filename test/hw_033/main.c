#include "../../src/picofuse/hw/deviceio/private.h"
#include <picofuse/hw.h>
#include <picofuse/sys.h>
#include <pthread.h>
#include <string.h>
#include <test/test.h>
#include <unistd.h>

// hw_deviceio_xfr_async() on a host, for any backend, which a thread runs with
// the backend's blocking xfr: with a backend of its own, in memory, whose
// transfers take a while and must never overlap, and then with SPI and I2C
// where there's /dev/spidev0.0 or /dev/i2c-1, as on a Raspberry Pi. Host-only.

#define SLOW_MS 50

static volatile int _inside = 0; // transfers the backend is making at once
static volatile bool _overlapped = false;
static volatile int _xfrs = 0;

static size_t _xfr(hw_deviceio_t *device, void *data, size_t tx, size_t rx,
                   uint32_t timeout_ms) {
  (void)device;
  (void)timeout_ms;
  if (++_inside > 1) {
    _overlapped = true;
  }
  sys_sleep_ms(SLOW_MS);
  memset((uint8_t *)data + tx, 0x5A, rx);
  _xfrs++;
  _inside--;
  return tx + rx;
}

static size_t _read_reg(hw_deviceio_t *device, uint8_t reg, void *data, size_t len,
                        uint32_t timeout_ms) {
  (void)reg;
  return _xfr(device, data, 0, len, timeout_ms);
}

static const hw_deviceio_ops_t _ops = {.xfr = _xfr, .read_reg = _read_reg};

static pthread_mutex_t _lock = PTHREAD_MUTEX_INITIALIZER;
static int _callbacks = 0;
static size_t _transferred = 0;
static bool _elsewhere = false; // called on another thread than the test's
static pthread_t _main;
static int _chained = 0; // transfers left to start from the callback
static uint8_t _buf[64];

static void _on_done(hw_deviceio_t *device, size_t transferred, void *userdata) {
  (void)userdata;

  // The next is reserved before it's started, so the next callback, which can
  // start before this returns, sees the count it leaves, and given back if it's
  // refused, as it is once the device is closing
  pthread_mutex_lock(&_lock);
  bool again = _chained > 0;
  if (again) {
    _chained--;
  }
  pthread_mutex_unlock(&_lock);
  if (again && !hw_deviceio_xfr_async(device, _buf, 8, 0, _on_done, NULL)) {
    pthread_mutex_lock(&_lock);
    _chained++;
    pthread_mutex_unlock(&_lock);
  }

  // Counted once its bookkeeping is done
  pthread_mutex_lock(&_lock);
  _transferred = transferred;
  _elsewhere = !pthread_equal(pthread_self(), _main);
  _callbacks++;
  pthread_mutex_unlock(&_lock);
}

static int _chain_left(void) {
  pthread_mutex_lock(&_lock);
  int n = _chained;
  pthread_mutex_unlock(&_lock);
  return n;
}

static void _chain(int n) {
  pthread_mutex_lock(&_lock);
  _chained = n;
  pthread_mutex_unlock(&_lock);
}

static int _count(void) {
  pthread_mutex_lock(&_lock);
  int n = _callbacks;
  pthread_mutex_unlock(&_lock);
  return n;
}

// Waits for the callbacks, for up to a second
static bool _wait(int n) {
  for (int i = 0; i < 1000 && _count() < n; i++) {
    sys_sleep_ms(1);
  }
  return _count() >= n;
}

test_main_hw(0) {
  _main = pthread_self();
  hw_deviceio_t *device = _hw_deviceio_alloc_handle(&_ops, hw_deviceio_spi);
  test_assert(device != NULL);

  // Not without a callback, or anything to transfer
  test_assert(!hw_deviceio_xfr_async(device, _buf, 4, 0, NULL, NULL));
  test_assert(!hw_deviceio_xfr_async(device, _buf, 0, 0, _on_done, NULL));

  // In the background, on another thread, and one at a time
  memset(_buf, 0, sizeof(_buf));
  uint64_t start = sys_timestamp_ms();
  test_assert(hw_deviceio_xfr_async(device, _buf, 4, 8, _on_done, NULL));
  test_assert(sys_timestamp_ms() - start < SLOW_MS / 2); // it didn't wait
  test_assert(!hw_deviceio_xfr_async(device, _buf, 4, 0, _on_done, NULL));
  test_assert(_wait(1));
  test_assert(_transferred == 12 && _elsewhere);
  test_assert(_buf[3] == 0 && _buf[4] == 0x5A && _buf[11] == 0x5A && _buf[12] == 0);

  // A blocking transfer, and a register's, wait for one in the background
  test_assert(hw_deviceio_xfr_async(device, _buf, 4, 0, _on_done, NULL));
  test_assert(hw_deviceio_xfr(device, _buf, 4, 0, 0) == 4);
  test_assert(_count() == 2 || _xfrs == 3); // the callback may still be on its way
  test_assert(_wait(2));

  // Started from the callback, one after another
  _chain(3);
  test_assert(hw_deviceio_xfr_async(device, _buf, 8, 0, _on_done, NULL));
  test_assert(_wait(6) && _chain_left() == 0 && _transferred == 8);

  // Blocking transfers and register reads on this thread, while transfers chain
  // from the callback on others, never overlap
  int before_chain = _count();
  _chain(5);
  test_assert(hw_deviceio_xfr_async(device, _buf, 8, 0, _on_done, NULL));
  for (int i = 0; i < 4; i++) {
    uint8_t reg[4];
    test_assert(hw_deviceio_xfr(device, _buf, 4, 0, 0) == 4);
    test_assert(hw_deviceio_read_reg(device, 0x10, reg, sizeof(reg), 0) == sizeof(reg));
  }
  test_assert(_wait(before_chain + 6) && !_overlapped);

  // Deinitialized while transfers chain from the callback: the one running
  // finishes, and its callback, before it returns, and no more start
  int xfrs = _xfrs;
  int before = _count();
  _chain(100);
  test_assert(hw_deviceio_xfr_async(device, _buf, 8, 0, _on_done, NULL));
  hw_deviceio_deinit(device);
  int after = _count();
  test_assert(after > before && _xfrs == xfrs + (after - before));
  sys_sleep_ms(2 * SLOW_MS);
  test_assert(_count() == after && _xfrs == xfrs + (after - before));
  test_assert(!_overlapped && _chain_left() > 0);
  _chain(0);

  // SPI and I2C, where there are, with whatever they return
  if (access("/dev/spidev0.0", R_OK | W_OK) == 0) {
    hw_deviceio_t *spi = hw_spi_init_device("/dev/spidev0.0", NULL, 1000000, NULL);
    test_assert(spi != NULL);
    int before = _count();
    test_assert(hw_deviceio_xfr_async(spi, _buf, 32, 0, _on_done, NULL));
    test_assert(_wait(before + 1) && _transferred == 32);
    sys_printf("[hw_033] SPI: %u bytes in the background\n", (unsigned)_transferred);
    hw_deviceio_deinit(spi);
  } else {
    sys_printf("[hw_033] no /dev/spidev0.0\n");
  }
  if (access("/dev/i2c-1", R_OK | W_OK) == 0) {
    hw_deviceio_t *i2c = hw_i2c_init_device("/dev/i2c-1", 0x77);
    test_assert(i2c != NULL);
    int before = _count();
    test_assert(hw_deviceio_xfr_async(i2c, _buf, 1, 1, _on_done, NULL));
    test_assert(_wait(before + 1));
    sys_printf("[hw_033] I2C: %u bytes in the background, 0 if nothing answers\n",
               (unsigned)_transferred);
    hw_deviceio_deinit(i2c);
  } else {
    sys_printf("[hw_033] no /dev/i2c-1\n");
  }
}

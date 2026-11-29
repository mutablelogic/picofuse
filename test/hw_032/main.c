#include <hardware/regs/spi.h>
#include <hardware/spi.h>
#include <pico/time.h>
#include <hardware/sync.h>
#include <picofuse/hw.h>
#include <picofuse/sys.h>
#include <string.h>
#include <test/test.h>

// SPI by DMA on a Pico: blocking transfers, which are by DMA from
// HW_SPI_DMA_MIN_BYTES, and transfers in the background, with
// hw_deviceio_xfr_async() and its callback. With the SPI block's own
// loopback, so what's sent comes back, and nothing has to be wired: what's read
// is the zeroes sent while reading. Pico-only.

#define BAUD 31250000u
#define BIG 32768u

static uint8_t _buf[BIG + 64];
static volatile int _callbacks = 0;
static volatile bool _running = false; // until the callback
static volatile size_t _transferred = 0;
static volatile int _chained = 0; // transfers left to start from the callback
static int _tag; // the callback's userdata

static void _on_done(hw_deviceio_t *device, size_t transferred, void *userdata) {
  test_assert(userdata == &_tag);
  _transferred = transferred;
  _callbacks++;
  // The next, unless the device is closing, when it's refused
  if (_chained > 0 && hw_deviceio_xfr_async(device, _buf, 1024, 0, _on_done, &_tag)) {
    _chained--;
    return;
  }
  _running = false;
}

// Starts one, which runs until its callback
static bool _start(hw_deviceio_t *spi, size_t tx, size_t rx) {
  _running = true;
  if (!hw_deviceio_xfr_async(spi, _buf, tx, rx, _on_done, &_tag)) {
    _running = false;
    return false;
  }
  return true;
}

// Waits for it, for up to a second
static bool _wait(void) {
  uint64_t start = time_us_64();
  while (_running && time_us_64() - start < 1000000) {
    tight_loop_contents();
  }
  return !_running;
}

static bool _zeroes(const uint8_t *p, size_t n) {
  for (size_t i = 0; i < n; i++) {
    if (p[i] != 0) {
      return false;
    }
  }
  return true;
}

test_main_hw(0) {
  hw_deviceio_t *spi = hw_spi_init_default(BAUD, NULL);
  test_assert(spi != NULL);

  // The block's own loopback, from transmit to receive
  spi_hw_t *hw = spi_get_hw(spi_default);
  hw->cr1 &= ~SPI_SSPCR1_SSE_BITS;
  hw->cr1 |= SPI_SSPCR1_LBM_BITS;
  hw->cr1 |= SPI_SSPCR1_SSE_BITS;

  // Nothing to transfer in the background, or no callback
  test_assert(!hw_deviceio_xfr_async(spi, _buf, 0, 0, _on_done, &_tag));
  test_assert(!hw_deviceio_xfr_async(spi, NULL, 4, 0, _on_done, &_tag));
  test_assert(!hw_deviceio_xfr_async(spi, _buf, 4, 0, NULL, NULL));

  // Blocking, by the CPU and by DMA, reading what comes back
  for (size_t n = 4; n <= 4096; n *= 4) {
    memset(_buf, 0xAA, sizeof(_buf));
    test_assert(hw_deviceio_xfr(spi, _buf, n, n, 0) == 2 * n);
    test_assert(_zeroes(_buf + n, n));
    test_assert(_buf[0] == 0xAA && _buf[2 * n] == 0xAA);
    test_assert(hw_deviceio_xfr(spi, _buf, 0, n, 0) == n);
    test_assert(_zeroes(_buf, n));
  }

  // A blocking write by DMA takes about as long as its bytes on the wire
  uint64_t start = time_us_64();
  test_assert(hw_deviceio_xfr(spi, _buf, BIG, 0, 0) == BIG);
  uint64_t blocking_us = time_us_64() - start;
  uint64_t wire_us = (uint64_t)BIG * 8u * 1000000u / BAUD;
  sys_printf("[hw_032] %u bytes in %uus blocking, %uus on the wire\n", BIG,
             (unsigned)blocking_us, (unsigned)wire_us);

  // In the background, while the CPU does something else
  _callbacks = 0;
  start = time_us_64();
  test_assert(_start(spi, BIG, 0));
  test_assert(!hw_deviceio_xfr_async(spi, _buf, 4, 0, _on_done, &_tag)); // already running
  uint32_t spins = 0;
  while (_running) {
    spins++;
  }
  uint64_t async_us = time_us_64() - start;
  sys_printf("[hw_032] %u bytes in %uus in the background, %u loops meanwhile\n", BIG,
             (unsigned)async_us, (unsigned)spins);
  test_assert(_callbacks == 1 && _transferred == BIG);
  test_assert(spins > 1000);

  // Written and then read, in the background
  memset(_buf, 0xAA, sizeof(_buf));
  _callbacks = 0;
  test_assert(_start(spi, 100, 200) && _wait());
  test_assert(_callbacks == 1 && _transferred == 300);
  test_assert(_zeroes(_buf + 100, 200) && _buf[0] == 0xAA);

  // A blocking transfer waits for one in the background
  _callbacks = 0;
  test_assert(_start(spi, BIG, 0));
  test_assert(hw_deviceio_xfr(spi, _buf, 8, 8, 0) == 16);
  test_assert(_callbacks == 1 && !_running);

  // Started from the callback, one after another
  _callbacks = 0;
  _chained = 5;
  test_assert(_start(spi, 1024, 0) && _wait());
  test_assert(_callbacks == 6 && _chained == 0 && _transferred == 1024);

  // A blocking transfer by DMA doesn't need the interrupt, so it works with
  // interrupts masked
  memset(_buf, 0xAA, sizeof(_buf));
  uint32_t irqs = save_and_disable_interrupts();
  size_t masked = hw_deviceio_xfr(spi, _buf, 64, 64, 0);
  restore_interrupts(irqs);
  test_assert(masked == 128 && _zeroes(_buf + 64, 64));

  // Replaced by another on the same block while one runs, which finishes first
  _callbacks = 0;
  _chained = 0;
  test_assert(_start(spi, BIG, 0));
  hw_deviceio_t *again = hw_spi_init_default(BAUD, NULL);
  test_assert(again != NULL);
  test_assert(_callbacks == 1 && !_running);
  spi = again;
  hw->cr1 &= ~SPI_SSPCR1_SSE_BITS;
  hw->cr1 |= SPI_SSPCR1_LBM_BITS;
  hw->cr1 |= SPI_SSPCR1_SSE_BITS;
  test_assert(hw_deviceio_xfr(spi, _buf, 0, 64, 0) == 64 && _zeroes(_buf, 64));

  // Deinitialized while transfers chain from the callback: the one running
  // finishes, and its callback, and no more start
  _callbacks = 0;
  _chained = 100;
  test_assert(_start(spi, 1024, 0));
  hw_deviceio_t *closing = spi;
  hw_deviceio_deinit(closing);
  int after = _callbacks;
  test_assert(after >= 1 && _chained > 0);
  sys_sleep_ms(10);
  test_assert(_callbacks == after);
  spi = hw_spi_init_default(BAUD, NULL);
  test_assert(spi != NULL);
  _chained = 0;

  // Deinitialized while one runs, which waits for it, and the bus can be had again
  _callbacks = 0;
  test_assert(_start(spi, BIG, 0));
  hw_deviceio_deinit(spi);
  test_assert(_callbacks == 1 && !_running);
  spi = hw_spi_init_default(BAUD, NULL);
  test_assert(spi != NULL);
  test_assert(hw_deviceio_xfr(spi, _buf, 64, 0, 0) == 64);
  hw_deviceio_deinit(spi);
}

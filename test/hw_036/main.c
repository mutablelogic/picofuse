#include <hardware/spi.h>
#include <pico.h>
#include <picofuse/hw.h>
#include <picofuse/sys.h>
#include <string.h>
#include <test/test.h>

// An SD card in a Pimoroni Presto's slot, on SPI0 with chip select on GPIO 39:
// read only, so a card's contents are safe. Its first block, read twice, is a
// boot sector or partition table; its last can be read, and the one past it
// can't. Without a card, it's skipped. Presto-only.

static uint8_t _block[512];
static uint8_t _again[512];

test_main_hw(0) {
  hw_deviceio_t *spi = hw_spi_init_default(400000, NULL);
  hw_gpio_t *cs = hw_gpio_init(0, PRESTO_SD_CS_PIN, hw_gpio_output);
  test_assert(spi != NULL && cs != NULL);

  hw_block_t *card = hw_sdcard_init(spi, cs);
  test_assert(card != NULL);
  if (!(hw_sdcard_status(card) & hw_sdcard_ready)) {
    sys_printf("[hw_036] no SD card in the slot, skipping\n");
    hw_block_deinit(card);
    hw_gpio_deinit(cs);
    hw_deviceio_deinit(spi);
    return;
  }

  hw_sdcard_status_t status = hw_sdcard_status(card);
  size_t count = hw_block_count(card);
  sys_printf("[hw_036] %s card, %u blocks of %u bytes (%u MiB)\n",
             (status & hw_sdcard_hc) ? "SDHC/SDXC" : "SDSC", (unsigned)count,
             (unsigned)hw_block_size(card), (unsigned)(count / 2048));
  test_assert(status & hw_sdcard_ready);
  test_assert(!(status & hw_sdcard_error));
  test_assert(hw_block_size(card) == 512 && count > 0);

  // The first block, twice, the same, and a boot sector or partition table
  test_assert(hw_block_read(card, 0, _block));
  test_assert(hw_block_read(card, 0, _again));
  test_assert(memcmp(_block, _again, sizeof(_block)) == 0);
  sys_printf("[hw_036] block 0 ends %02X %02X\n", _block[510], _block[511]);
  test_assert(_block[510] == 0x55 && _block[511] == 0xAA);

  // The last block, and not the one after it
  test_assert(hw_block_read(card, count - 1, _block));
  test_assert(!hw_block_read(card, count, _block));
  test_assert(!(hw_sdcard_status(card) & hw_sdcard_error));

  // Many in a row, with the first the same as before, at the speed SPI's
  // divider gives. They aren't timed: the timer pauses while the debugger
  // halts a core, which the test runner's does.
  test_assert(hw_block_read(card, 0, _again));
  for (size_t i = 0; i < 256; i++) {
    test_assert(hw_block_read(card, i, _block));
    if (i == 0) {
      test_assert(memcmp(_block, _again, sizeof(_block)) == 0);
    }
  }
  sys_printf("[hw_036] 256 blocks read at %u Hz\n", (unsigned)spi_get_baudrate(spi0));

  hw_block_deinit(card);
  hw_gpio_deinit(cs);
  hw_deviceio_deinit(spi);
}

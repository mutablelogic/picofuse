#include <pico.h>
#include <picofuse/fs.h>
#include <picofuse/hw.h>
#include <picofuse/sys.h>
#include <test/test.h>

// The SD card in a Pimoroni Presto's slot, mounted: its filesystem, label and
// space. Read only, so a card's contents are safe. Without a card, or one
// with a filesystem it doesn't know, it's skipped. Presto-only.

test_main_hw(0) {
  hw_deviceio_t *spi = hw_spi_init_default(400000, NULL);
  hw_gpio_t *cs = hw_gpio_init(0, PRESTO_SD_CS_PIN, hw_gpio_output);
  test_assert(spi != NULL && cs != NULL);
  hw_block_t *card = hw_sdcard_init(spi, cs);
  test_assert(card != NULL);

  if (!(hw_sdcard_status(card) & hw_sdcard_ready)) {
    sys_printf("[fs_002] no card: skipped\n");
  } else {
    uint64_t start = sys_timestamp_ms();
    fs_volume_t *volume = fs_volume_init(card);
    uint64_t mounted = sys_timestamp_ms() - start;
    if (volume == NULL) {
      sys_printf("[fs_002] no filesystem it knows: skipped\n");
    } else {
      char label[FS_VOLUME_LABEL_SIZE];
      uint64_t total = 0, free = 0;
      test_assert(fs_volume_label(volume, label, sizeof(label)));
      start = sys_timestamp_ms();
      test_assert(fs_volume_space(volume, &total, &free) && free <= total && total > 0);
      sys_printf("[fs_002] %s \"%s\", mounted in %u ms: %u MiB, %u MiB free (%u ms)\n",
                 fs_volume_type(volume) == fs_volume_fat ? "FAT" : "LittleFS", label,
                 (unsigned)mounted, (unsigned)(total >> 20), (unsigned)(free >> 20),
                 (unsigned)(sys_timestamp_ms() - start));
      fs_volume_deinit(volume);
    }
  }

  hw_block_deinit(card);
  hw_gpio_deinit(cs);
  hw_deviceio_deinit(spi);
}

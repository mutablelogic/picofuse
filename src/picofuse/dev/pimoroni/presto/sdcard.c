#include <picofuse/dev/pimoroni/presto.h>
#include <picofuse/sys.h>
#include <pico.h> // the board header, with its PRESTO_SD_ pins

///////////////////////////////////////////////////////////////////////////////
// GLOBALS

// The slot's card, its SPI device and its pins, of which there's one, while it's
// started: SCK, MOSI, MISO and the card's chip select
static sys_atomic_t _dev_presto_sdcard_used = {0};
static hw_block_t *_dev_presto_sdcard;
static hw_deviceio_t *_dev_presto_sdcard_spi;
static hw_gpio_t *_dev_presto_sdcard_pins[4];

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

// Releases what's been had, in reverse, and the slot
static void _dev_presto_sdcard_release(void) {
  hw_block_deinit(_dev_presto_sdcard);
  hw_deviceio_deinit(_dev_presto_sdcard_spi);
  for (int i = 0; i < 4; i++) {
    hw_gpio_deinit(_dev_presto_sdcard_pins[i]);
    _dev_presto_sdcard_pins[i] = NULL;
  }
  _dev_presto_sdcard = NULL;
  _dev_presto_sdcard_spi = NULL;
  sys_atomic_set(&_dev_presto_sdcard_used, 0);
}

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

hw_block_t *dev_presto_sdcard_init(void) {
  uint32_t unused = 0;
  if (!sys_atomic_compare_swap(&_dev_presto_sdcard_used, &unused, 1)) {
    return NULL; // it's started already
  }
  _dev_presto_sdcard_pins[0] = hw_gpio_init(0, PRESTO_SD_SCK_PIN, hw_gpio_spi);
  _dev_presto_sdcard_pins[1] = hw_gpio_init(0, PRESTO_SD_MOSI_PIN, hw_gpio_spi);
  _dev_presto_sdcard_pins[2] = hw_gpio_init(0, PRESTO_SD_MISO_PIN, hw_gpio_spi);
  _dev_presto_sdcard_pins[3] = hw_gpio_init(0, PRESTO_SD_CS_PIN, hw_gpio_output);
  bool ok = true;
  for (int i = 0; i < 4; i++) {
    ok = ok && _dev_presto_sdcard_pins[i] != NULL;
  }
  if (ok) {
    _dev_presto_sdcard_spi =
        hw_spi_init(PRESTO_SD_SPI, _dev_presto_sdcard_pins[0], _dev_presto_sdcard_pins[1],
                    _dev_presto_sdcard_pins[2], _dev_presto_sdcard_pins[3], 400000, NULL);
    _dev_presto_sdcard =
        _dev_presto_sdcard_spi == NULL ? NULL : hw_sdcard_init(_dev_presto_sdcard_spi);
  }
  // What it's got, as once it's released, another core can start it
  hw_block_t *sdcard = _dev_presto_sdcard;
  if (sdcard == NULL) {
    _dev_presto_sdcard_release();
  }
  return sdcard;
}

void dev_presto_sdcard_deinit(hw_block_t *sdcard) {
  if (sdcard != NULL && sdcard == _dev_presto_sdcard) {
    _dev_presto_sdcard_release();
  }
}

#pragma once
#include <pico.h>
#include <picofuse/hw.h>

// The SPI device for a Pimoroni Presto's SD card slot: SPI0, with the card's
// chip select on GPIO 39, which the device drives. Its pins stay the caller's,
// released after the device with presto_sd_spi_deinit().

typedef struct {
  hw_gpio_t *pins[4]; // SCK, MOSI, MISO, CS
} presto_sd_pins_t;

static inline hw_deviceio_t *presto_sd_spi(presto_sd_pins_t *pins) {
  pins->pins[0] = hw_gpio_init(0, PRESTO_SD_SCK_PIN, hw_gpio_spi);
  pins->pins[1] = hw_gpio_init(0, PRESTO_SD_MOSI_PIN, hw_gpio_spi);
  pins->pins[2] = hw_gpio_init(0, PRESTO_SD_MISO_PIN, hw_gpio_spi);
  pins->pins[3] = hw_gpio_init(0, PRESTO_SD_CS_PIN, hw_gpio_output);
  for (int i = 0; i < 4; i++) {
    if (pins->pins[i] == NULL) {
      return NULL;
    }
  }
  return hw_spi_init(PRESTO_SD_SPI, pins->pins[0], pins->pins[1], pins->pins[2], pins->pins[3],
                     400000, NULL);
}

static inline void presto_sd_spi_deinit(hw_deviceio_t *spi, presto_sd_pins_t *pins) {
  hw_deviceio_deinit(spi);
  for (int i = 0; i < 4; i++) {
    hw_gpio_deinit(pins->pins[i]);
  }
}

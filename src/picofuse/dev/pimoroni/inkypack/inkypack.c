#include <picofuse/dev/pimoroni/inkypack.h>
#include <picofuse/hw.h>
#include <picofuse/sys.h>

// Pimoroni's Pico Inky Pack: its UC8151 on SPI0, at 12 MHz as Pimoroni's
// driver has it, and its buttons, which pull their pins low, as HID inputs.

///////////////////////////////////////////////////////////////////////////////
// CONSTANTS

#define INKYPACK_SPI 0u
#define INKYPACK_SPI_HZ 12000000u
#define INKYPACK_MISO 16u
#define INKYPACK_CS 17u
#define INKYPACK_SCK 18u
#define INKYPACK_MOSI 19u
#define INKYPACK_DC 20u
#define INKYPACK_RST 21u
#define INKYPACK_BUSY 26u

///////////////////////////////////////////////////////////////////////////////
// TYPES

struct dev_inkypack_t {
  hw_gpio_t *sck, *mosi, *miso, *cs, *dc, *rst, *busy;
  hw_deviceio_t *spi;
  dev_uc8151_t *uc8151;
  pix_display_t *display;
};

// The one pack, which a board can only have one of, and whether it's in use
static dev_inkypack_t _inkypack;
static sys_atomic_t _inkypack_used = {0};

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

static void _inkypack_free(dev_inkypack_t *inky) {
  pix_display_deinit(inky->display);
  dev_uc8151_deinit(inky->uc8151);
  hw_deviceio_deinit(inky->spi);
  hw_gpio_t *pins[] = {inky->busy, inky->rst, inky->dc, inky->cs,
                       inky->miso, inky->mosi, inky->sck};
  for (size_t i = 0; i < sizeof(pins) / sizeof(pins[0]); i++) {
    hw_gpio_deinit(pins[i]);
  }
  sys_atomic_set(&_inkypack_used, 0);
}

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

dev_inkypack_t *dev_inkypack_init(const dev_uc8151_config_t *config) {
  uint32_t unused = 0;
  if (!sys_atomic_compare_swap(&_inkypack_used, &unused, 1)) {
    return NULL; // there's one already
  }
  dev_inkypack_t *inky = &_inkypack;
  *inky = (dev_inkypack_t){0};
  inky->sck = hw_gpio_init(0, INKYPACK_SCK, hw_gpio_spi);
  inky->mosi = hw_gpio_init(0, INKYPACK_MOSI, hw_gpio_spi);
  inky->miso = hw_gpio_init(0, INKYPACK_MISO, hw_gpio_spi);
  inky->cs = hw_gpio_init(0, INKYPACK_CS, hw_gpio_none);
  inky->dc = hw_gpio_init(0, INKYPACK_DC, hw_gpio_none);
  inky->rst = hw_gpio_init(0, INKYPACK_RST, hw_gpio_none);
  inky->busy = hw_gpio_init(0, INKYPACK_BUSY, hw_gpio_none);
  if (inky->sck == NULL || inky->mosi == NULL || inky->miso == NULL || inky->cs == NULL ||
      inky->dc == NULL || inky->rst == NULL || inky->busy == NULL) {
    _inkypack_free(inky);
    return NULL;
  }
  hw_spi_config_t spi_config = {.cs_active_low = true, .mode = hw_spi_mode_0, .bits_per_word = 8};
  inky->spi =
      hw_spi_init(INKYPACK_SPI, inky->sck, inky->mosi, inky->miso, inky->cs, INKYPACK_SPI_HZ, &spi_config);
  if (inky->spi != NULL) {
    inky->uc8151 = dev_uc8151_init(inky->spi, inky->dc, inky->rst, inky->busy, config);
  }
  if (inky->uc8151 != NULL) {
    inky->display = dev_uc8151_display(inky->uc8151);
  }
  if (inky->display == NULL) {
    _inkypack_free(inky);
    return NULL;
  }
  return inky;
}

void dev_inkypack_deinit(dev_inkypack_t *inky) {
  if (inky != NULL) {
    _inkypack_free(inky);
  }
}

///////////////////////////////////////////////////////////////////////////////
// METHODS

pix_display_t *dev_inkypack_display(dev_inkypack_t *inky) {
  return inky == NULL ? NULL : inky->display;
}

dev_uc8151_t *dev_inkypack_uc8151(dev_inkypack_t *inky) {
  return inky == NULL ? NULL : inky->uc8151;
}

bool dev_inkypack_register_hid(dev_inkypack_t *inky, hid_t *instance, void *userdata) {
  if (inky == NULL || instance == NULL) {
    return false;
  }
  static const struct {
    uint8_t pin;
    uint16_t keycode;
  } buttons[] = {
      {DEV_INKYPACK_BUTTON_A, KEYCODE_A},
      {DEV_INKYPACK_BUTTON_B, KEYCODE_B},
      {DEV_INKYPACK_BUTTON_C, KEYCODE_C},
  };
  hid_device_t *devices[3] = {NULL};
  hid_gpio_config_t config = {.mode = hw_gpio_pullup,
                               .invert = true,
                               .repeat_interval_ms = 100,
                               .hid_class = hid_class_joystick};
  for (size_t i = 0; i < 3; i++) {
    // Pressed low, so a falling edge is a press
    devices[i] = hid_register_gpio(instance, buttons[i].pin, buttons[i].keycode, &config,
                                   userdata);
    if (devices[i] == NULL) {
      while (i-- > 0) {
        hid_deregister(instance, devices[i]);
      }
      return false;
    }
  }
  return true;
}

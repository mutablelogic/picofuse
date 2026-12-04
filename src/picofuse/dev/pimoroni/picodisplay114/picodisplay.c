#include <picofuse/dev/pimoroni/picodisplay.h>
#include <picofuse/sys.h>
#include "private.h"

// Pimoroni's Pico Display Packs, 1.14" and 2.8": their ST7789 on SPI0, the
// backlight and RGB LED on PWM, and their buttons, which pull their pins low,
// as HID inputs. The 2.8" is in ../picodisplay280.

///////////////////////////////////////////////////////////////////////////////
// CONSTANTS

#define PICODISPLAY_SPI 0u
#define PICODISPLAY_SPI_HZ 62500000u
#define PICODISPLAY_DC 16u
#define PICODISPLAY_CS 17u
#define PICODISPLAY_SCK 18u
#define PICODISPLAY_MOSI 19u
#define PICODISPLAY_BACKLIGHT 20u
#define PICODISPLAY_TE 21u
#define PICODISPLAY_PWM_PERIOD_NS 1000000u // 1 kHz

///////////////////////////////////////////////////////////////////////////////
// TYPES

struct dev_picodisplay_t {
  hw_gpio_t *sck, *mosi, *miso, *cs, *dc, *te;
  hw_deviceio_t *spi;
  dev_st7789_t *st7789;
  pix_display_t *display;
  hw_gpio_t *backlight_pin;
  hw_pwm_t *backlight_pwm;
  hw_led_t *backlight;
  hw_gpio_t *led_pin[3];
  hw_pwm_t *led_pwm[3];
  hw_led_t *led;
};

// The 1.14", which has no MISO, so GP4 and GP5 are left for the board's I2C
static const _dev_picodisplay_model_t _picodisplay_114 = {
    .width = 135, .height = 240, .miso = _DEV_PICODISPLAY_NO_MISO, .led = {6, 7, 8}};

// The one pack, of either size, which a board can only have one of, and
// whether it's in use
static dev_picodisplay_t _picodisplay;
static sys_atomic_t _picodisplay_used = {0};

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

// A pin on PWM, at a duty which holds it off: low, or high for one lit low
static bool _picodisplay_pwm(uint8_t pin, bool lit_low, hw_gpio_t **out_gpio,
                             hw_pwm_t **out_pwm) {
  *out_gpio = hw_gpio_init(0, pin, hw_gpio_pwm);
  if (*out_gpio == NULL) {
    return false;
  }
  hw_pwm_config_t config = {.period_ns = PICODISPLAY_PWM_PERIOD_NS,
                            .duty_percent = lit_low ? 100.0f : 0.0f,
                            .enabled = true};
  *out_pwm = hw_pwm_init(*out_gpio, NULL, NULL, &config);
  return *out_pwm != NULL;
}

static void _picodisplay_free(dev_picodisplay_t *pack) {
  hw_led_clear(pack->led);
  hw_led_deinit(pack->led);
  hw_led_clear(pack->backlight);
  hw_led_deinit(pack->backlight);
  for (int i = 0; i < 3; i++) {
    hw_pwm_deinit(pack->led_pwm[i]);
    hw_gpio_deinit(pack->led_pin[i]);
  }
  hw_pwm_deinit(pack->backlight_pwm);
  hw_gpio_deinit(pack->backlight_pin);
  pix_display_deinit(pack->display);
  dev_st7789_deinit(pack->st7789);
  hw_deviceio_deinit(pack->spi);
  hw_gpio_t *pins[] = {pack->te, pack->dc, pack->cs, pack->miso, pack->mosi, pack->sck};
  for (size_t i = 0; i < sizeof(pins) / sizeof(pins[0]); i++) {
    hw_gpio_deinit(pins[i]);
  }
  sys_atomic_set(&_picodisplay_used, 0);
}

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

dev_picodisplay_t *dev_picodisplay_init(uint16_t rotation) {
  return _dev_picodisplay_init(&_picodisplay_114, rotation);
}

dev_picodisplay_t *_dev_picodisplay_init(const _dev_picodisplay_model_t *model,
                                         uint16_t rotation) {
  if (rotation != 0 && rotation != 90 && rotation != 180 && rotation != 270) {
    return NULL;
  }
  uint32_t unused = 0;
  if (!sys_atomic_compare_swap(&_picodisplay_used, &unused, 1)) {
    return NULL; // there's one already, of either size
  }
  dev_picodisplay_t *pack = &_picodisplay;
  *pack = (dev_picodisplay_t){0};

  // The backlight and LED first, so they're off while the panel starts
  bool ok = _picodisplay_pwm(PICODISPLAY_BACKLIGHT, false, &pack->backlight_pin,
                             &pack->backlight_pwm);
  for (int i = 0; ok && i < 3; i++) {
    ok = _picodisplay_pwm(model->led[i], true, &pack->led_pin[i], &pack->led_pwm[i]);
  }
  if (ok) {
    pack->backlight = hw_led_init_pwm(pack->backlight_pwm);
    pack->led = hw_led_init_rgb(pack->led_pwm[0], pack->led_pwm[1], pack->led_pwm[2], true);
    ok = pack->backlight != NULL && pack->led != NULL;
  }

  // The panel
  if (ok) {
    pack->sck = hw_gpio_init(0, PICODISPLAY_SCK, hw_gpio_spi);
    pack->mosi = hw_gpio_init(0, PICODISPLAY_MOSI, hw_gpio_spi);
    if (model->miso != _DEV_PICODISPLAY_NO_MISO) {
      pack->miso = hw_gpio_init(0, model->miso, hw_gpio_spi);
    }
    pack->cs = hw_gpio_init(0, PICODISPLAY_CS, hw_gpio_none);
    pack->dc = hw_gpio_init(0, PICODISPLAY_DC, hw_gpio_none);
    pack->te = hw_gpio_init(0, PICODISPLAY_TE, hw_gpio_input);
    ok = pack->sck != NULL && pack->mosi != NULL && pack->cs != NULL && pack->dc != NULL &&
         pack->te != NULL &&
         (pack->miso != NULL || model->miso == _DEV_PICODISPLAY_NO_MISO);
  }
  if (ok) {
    hw_spi_config_t spi_config = {
        .cs_active_low = true, .mode = hw_spi_mode_0, .bits_per_word = 8};
    pack->spi = hw_spi_init(PICODISPLAY_SPI, pack->sck, pack->mosi, pack->miso, NULL,
                            PICODISPLAY_SPI_HZ, &spi_config);
    ok = pack->spi != NULL;
  }
  if (ok) {
    dev_st7789_config_t config = {
        .width = model->width, .height = model->height, .rotation = rotation, .te_pin = pack->te};
    pack->st7789 = dev_st7789_init(pack->spi, pack->cs, pack->dc, NULL, &config);
    ok = pack->st7789 != NULL;
  }
  if (ok) {
    pack->display = dev_st7789_display(pack->st7789);
    ok = pack->display != NULL;
  }
  if (!ok || !hw_led_set(pack->backlight, 0, true)) {
    _picodisplay_free(pack);
    return NULL;
  }
  return pack;
}

void dev_picodisplay_deinit(dev_picodisplay_t *pack) {
  if (pack != NULL) {
    _picodisplay_free(pack);
  }
}

///////////////////////////////////////////////////////////////////////////////
// METHODS

pix_display_t *dev_picodisplay_display(dev_picodisplay_t *pack) {
  return pack == NULL ? NULL : pack->display;
}

dev_st7789_t *dev_picodisplay_st7789(dev_picodisplay_t *pack) {
  return pack == NULL ? NULL : pack->st7789;
}

hw_led_t *dev_picodisplay_backlight(dev_picodisplay_t *pack) {
  return pack == NULL ? NULL : pack->backlight;
}

hw_led_t *dev_picodisplay_led(dev_picodisplay_t *pack) {
  return pack == NULL ? NULL : pack->led;
}

bool dev_picodisplay_register_hid(dev_picodisplay_t *pack, hid_t *instance, void *userdata) {
  if (pack == NULL || instance == NULL) {
    return false;
  }
  static const struct {
    uint8_t pin;
    uint16_t keycode;
  } buttons[] = {
      {DEV_PICODISPLAY_BUTTON_A, KEYCODE_A},
      {DEV_PICODISPLAY_BUTTON_B, KEYCODE_B},
      {DEV_PICODISPLAY_BUTTON_X, KEYCODE_X},
      {DEV_PICODISPLAY_BUTTON_Y, KEYCODE_Y},
  };
  hid_device_t *devices[4] = {NULL};
  hid_gpio_config_t config = {.mode = hw_gpio_pullup,
                               .invert = true,
                               .repeat_interval_ms = 100,
                               .hid_class = hid_class_joystick};
  for (size_t i = 0; i < 4; i++) {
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

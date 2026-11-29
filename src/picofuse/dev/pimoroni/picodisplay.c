#include <picofuse/dev/pimoroni/picodisplay.h>
#include <picofuse/sys.h>

// Pimoroni's Pico Display Pack: its ST7789 on SPI0, the backlight and RGB LED
// on PWM, and its buttons, which pull their pins low, as HID inputs.

///////////////////////////////////////////////////////////////////////////////
// CONSTANTS

#define PICODISPLAY_SPI 0u
#define PICODISPLAY_SPI_HZ 62500000u
#define PICODISPLAY_MISO 4u
#define PICODISPLAY_LED_R 6u
#define PICODISPLAY_LED_G 7u
#define PICODISPLAY_LED_B 8u
#define PICODISPLAY_DC 16u
#define PICODISPLAY_CS 17u
#define PICODISPLAY_SCK 18u
#define PICODISPLAY_MOSI 19u
#define PICODISPLAY_BACKLIGHT 20u
#define PICODISPLAY_WIDTH 135u
#define PICODISPLAY_HEIGHT 240u
#define PICODISPLAY_PWM_PERIOD_NS 1000000u // 1 kHz

///////////////////////////////////////////////////////////////////////////////
// TYPES

struct dev_picodisplay_t {
  hw_gpio_t *sck, *mosi, *miso, *cs, *dc;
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
  hw_gpio_t *pins[] = {pack->dc, pack->cs, pack->miso, pack->mosi, pack->sck};
  for (size_t i = 0; i < sizeof(pins) / sizeof(pins[0]); i++) {
    hw_gpio_deinit(pins[i]);
  }
  sys_free(pack);
}

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

dev_picodisplay_t *dev_picodisplay_init(uint16_t rotation) {
  if (rotation != 0 && rotation != 90 && rotation != 180 && rotation != 270) {
    return NULL;
  }
  dev_picodisplay_t *pack = sys_calloc(1, sizeof(*pack));
  if (pack == NULL) {
    return NULL;
  }

  // The backlight and LED first, so they're off while the panel starts
  static const uint8_t led_pins[3] = {PICODISPLAY_LED_R, PICODISPLAY_LED_G, PICODISPLAY_LED_B};
  bool ok = _picodisplay_pwm(PICODISPLAY_BACKLIGHT, false, &pack->backlight_pin,
                             &pack->backlight_pwm);
  for (int i = 0; ok && i < 3; i++) {
    ok = _picodisplay_pwm(led_pins[i], true, &pack->led_pin[i], &pack->led_pwm[i]);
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
    pack->miso = hw_gpio_init(0, PICODISPLAY_MISO, hw_gpio_spi);
    pack->cs = hw_gpio_init(0, PICODISPLAY_CS, hw_gpio_none);
    pack->dc = hw_gpio_init(0, PICODISPLAY_DC, hw_gpio_none);
    ok = pack->sck != NULL && pack->mosi != NULL && pack->miso != NULL && pack->cs != NULL &&
         pack->dc != NULL;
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
        .width = PICODISPLAY_WIDTH, .height = PICODISPLAY_HEIGHT, .rotation = rotation};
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
  for (size_t i = 0; i < 4; i++) {
    // Pressed low, so a falling edge is a press
    devices[i] = hid_register_gpio_pullup(instance, 0, buttons[i].pin, buttons[i].keycode, true,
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

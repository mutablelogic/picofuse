#include "led.h"

/** Stub implementation for Linux and Darwin */
uint8_t hw_led_gpio_default(hw_led_type_t *out_type, uint8_t *out_count) {
  if (out_type != NULL) {
    *out_type = hw_led_type_none;
  }
  if (out_count != NULL) {
    *out_count = 0;
  }
  return HW_LED_GPIO_NONE;
}

#if defined(__linux__)
/** The board's activity LED, as a Raspberry Pi names it, "ACT", or else "led0", which
 * the kernel's LED class needs root, or a udev rule (see the README), to control */
hw_led_t *hw_led_init_default(void) {
  hw_led_t *led = hw_led_init_device("ACT");
  return led != NULL ? led : hw_led_init_device("led0");
}
#else
/** Stub implementation for Darwin */
hw_led_t *hw_led_init_default(void) { return NULL; }
#endif

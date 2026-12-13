#include <picofuse/hw.h>
#include <picofuse/sys.h>

// Blinks the board's LED, a quarter of a second on and a quarter off, until
// it's stopped: a Pico's, on a GPIO or the Wi-Fi chip, or a Raspberry Pi's
// activity LED (see the README's "LEDs on Linux"). A Mac has none.

#define DELAY_MS 250

int main(int argc, char *argv[]) {
  sys_init(argc, argv, 0, sys_stdio_none);
  hw_init();

  hw_led_t *led = hw_led_init_default();
  if (led == NULL) {
    sys_puts("No LED.\n");
    hw_exit();
    sys_exit();
    return 1;
  }

  for (bool on = true;; on = !on) {
    hw_led_set(led, 0, on);
    sys_sleep_ms(DELAY_MS);
  }
}

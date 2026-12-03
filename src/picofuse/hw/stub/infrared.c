#include <picofuse/hw.h>
#include <stddef.h>

// No infrared on this platform: nothing initializes, so there's no handle
// to receive or transmit on

hw_infrared_t *hw_infrared_init(hw_gpio_t *rx_pin, hw_gpio_t *tx_pin,
                                const hw_infrared_config_t *config) {
  (void)rx_pin;
  (void)tx_pin;
  (void)config;
  return NULL;
}

hw_infrared_t *hw_infrared_init_device(const char *rx_device, const char *tx_device,
                                       const hw_infrared_config_t *config) {
  (void)rx_device;
  (void)tx_device;
  (void)config;
  return NULL;
}

void hw_infrared_deinit(hw_infrared_t *ir) { (void)ir; }

bool hw_infrared_can_receive(const hw_infrared_t *ir) {
  (void)ir;
  return false;
}

bool hw_infrared_can_send(const hw_infrared_t *ir) {
  (void)ir;
  return false;
}

bool hw_infrared_set_callback(hw_infrared_t *ir, hw_infrared_callback_t callback,
                              void *userdata) {
  (void)ir;
  (void)callback;
  (void)userdata;
  return false;
}

bool hw_infrared_transmit(hw_infrared_t *ir, const uint32_t *durations_us, size_t count) {
  (void)ir;
  (void)durations_us;
  (void)count;
  return false;
}

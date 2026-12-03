#include <picofuse/hid.h>
#include <picofuse/hw.h>
#include <picofuse/sys.h>
#include <test/test.h>

// hid_register_gpio(): NULL on a platform with no GPIO hardware at all
// (Darwin's stub backend - hw_gpio_count() reports 0, same guard as
// test/hw_001), and a full register/handle/userdata/deregister round trip on
// a platform that does have one, with its defaults, and its modes, inverted
// or not, and a mode which isn't an input's refused. Edge delivery itself
// needs a real driven pin to observe.
test_main_hw(0) {
  uint8_t bank = 0;
  uint8_t pin = 0;
  int userdata_sentinel = 0;

  sys_event_queue_t *queue = sys_event_queue_init(4);
  test_assert(queue != NULL);

  hid_t *instance = hid_init(queue);
  test_assert(instance != NULL);

  uint8_t count = hw_gpio_count(bank);
  sys_debugf("hid_005", "hw_gpio_count(%u) = %u", bank, count);
  if (count == 0) {
    test_assert(hid_register_gpio(instance, pin, KEYCODE_A, NULL, NULL) == NULL);
    hid_deinit(instance);
    sys_event_queue_deinit(queue);
    return;
  }

  hid_device_t *device =
      hid_register_gpio(instance, pin, KEYCODE_A, NULL, &userdata_sentinel);
  test_assert(device != NULL);

  const char *name = NULL;
  uint32_t id = 0;
  hid_type_t type = hid_type_none;
  hid_class_t hid_class = hid_class_unknown;
  test_assert(hid_device_info(device, &name, &id, &type, &hid_class));
  test_assert(id == (((uint32_t)bank << 16) | (uint32_t)pin));
  test_assert(type == hid_type_gpio);

  // hid_device_userdata() is always the caller's own pointer...
  test_assert(hid_device_userdata(device) == &userdata_sentinel);

  // ...while hid_device_handle() exposes the backing hw_gpio_t*, same as
  // hid_register_wifi()'s hw_wifi_t* handle.
  hw_gpio_t *gpio = (hw_gpio_t *)hid_device_handle(device);
  test_assert(gpio != NULL);
  test_assert(hw_gpio_pin(gpio) == pin);
  test_assert(hw_gpio_bank(gpio) == bank);
  test_assert(hw_gpio_get_mode(gpio) == hw_gpio_input);

  test_assert(hid_deregister(instance, device));
  test_assert(!hid_device_info(device, NULL, NULL, NULL, NULL));

  // Not with a mode which isn't an input's
  test_assert(hid_register_gpio(instance, pin, KEYCODE_A,
                                &(hid_gpio_config_t){.mode = hw_gpio_output}, NULL) == NULL);

  // Pulled up or down, either way round, on the same pin in turn
  for (int invert = 0; invert < 2; invert++) {
    device = hid_register_gpio(instance, pin, KEYCODE_A,
                               &(hid_gpio_config_t){.mode = hw_gpio_pullup, .invert = invert,
                                                    .debounce_ms = HID_GPIO_DEBOUNCE_NONE},
                               NULL);
    test_assert(device != NULL);
    test_assert(hw_gpio_get_mode((hw_gpio_t *)hid_device_handle(device)) == hw_gpio_pullup);
    test_assert(hid_deregister(instance, device));
    device = hid_register_gpio(instance, pin, KEYCODE_A,
                               &(hid_gpio_config_t){.mode = hw_gpio_pulldown, .invert = invert},
                               NULL);
    test_assert(device != NULL);
    test_assert(hw_gpio_get_mode((hw_gpio_t *)hid_device_handle(device)) == hw_gpio_pulldown);
    test_assert(hid_deregister(instance, device));
  }

  hid_deinit(instance);
  sys_event_queue_deinit(queue);
}

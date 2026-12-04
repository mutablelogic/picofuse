#include <picofuse/dev.h>
#include <picofuse/hid.h>
#include <picofuse/hw.h>
#include <picofuse/sys.h>
#include <test/test.h>

// A Qw/ST Pad, at any of its addresses on the default I2C bus, with nobody
// pressing its buttons. Without one, it passes having done nothing.
//
// Through the TCA9555 itself: its outputs are read back from its input
// register, which has every pin's level, so writes and reads are checked
// without anyone looking. Then through the pad: no buttons are held, its LEDs
// light one at a time, as their pins show, and as a HID device it reports nothing.

static const uint8_t _addresses[] = {DEV_QWSTPAD_I2C_ADDR, 0x23, 0x25, 0x27};

// LED 1's and LED 2's pins, which are outputs
#define LED1 (1u << 6)
#define LED2 (1u << 7)

static hw_deviceio_t *_find(void) {
  if (hw_i2c_count() == 0) {
    return NULL;
  }
  for (size_t i = 0; i < sizeof(_addresses); i++) {
    hw_deviceio_t *device = hw_i2c_init_default(_addresses[i]);
    if (device == NULL) {
      continue;
    }
    // Something else might be at one of its addresses, such as an LTR559 at
    // 0x23, which isn't taken for a TCA9555
    dev_tca9555_t *tca9555 =
        hw_i2c_detect(device, _addresses[i]) ? dev_tca9555_init(device) : NULL;
    if (tca9555 != NULL) {
      sys_printf("[dev_qwstpad] at 0x%02X\n", _addresses[i]);
      dev_tca9555_deinit(tca9555);
      return device;
    }
    hw_deviceio_deinit(device);
  }
  return NULL;
}

static void _test_tca9555(hw_deviceio_t *device) {
  test_assert(dev_tca9555_init(NULL) == NULL);
  dev_tca9555_t *tca9555 = dev_tca9555_init(device);
  test_assert(tca9555 != NULL);

  // LED 1 and 2 are outputs, the rest inputs, none inverted
  test_assert(dev_tca9555_configure(tca9555, (uint16_t)~(LED1 | LED2), 0, LED1 | LED2));
  uint16_t value = 0;
  test_assert(dev_tca9555_read(tca9555, &value));
  test_assert((value & (LED1 | LED2)) == (LED1 | LED2));

  // Setting one output leaves the other
  test_assert(dev_tca9555_write(tca9555, LED1, 0));
  test_assert(dev_tca9555_read(tca9555, &value));
  test_assert((value & (LED1 | LED2)) == LED2);
  test_assert(dev_tca9555_write(tca9555, LED2, 0));
  test_assert(dev_tca9555_read(tca9555, &value));
  test_assert((value & (LED1 | LED2)) == 0);
  test_assert(dev_tca9555_write(tca9555, LED1 | LED2, LED1 | LED2));
  test_assert(dev_tca9555_read(tca9555, &value));
  test_assert((value & (LED1 | LED2)) == (LED1 | LED2));

  test_assert(!dev_tca9555_read(NULL, &value) && !dev_tca9555_write(NULL, 0, 0));
  dev_tca9555_deinit(tca9555);
  dev_tca9555_deinit(NULL);
}

static void _test_pad(hw_deviceio_t *device) {
  test_assert(dev_qwstpad_init(NULL) == NULL);
  dev_qwstpad_t *pad = dev_qwstpad_init(device);
  test_assert(pad != NULL);

  uint16_t buttons = 0xFFFF;
  test_assert(dev_qwstpad_buttons(pad, &buttons) && buttons == 0);
  // Each LED lit in turn, its pin low and the others high, as another handle
  // on the TCA9555 reads them
  dev_tca9555_t *pins = dev_tca9555_init(device);
  test_assert(pins != NULL);
  static const uint16_t led_pins[4] = {1u << 6, 1u << 7, 1u << 9, 1u << 10};
  const uint16_t all = led_pins[0] | led_pins[1] | led_pins[2] | led_pins[3];
  uint16_t value;
  for (uint8_t i = 0; i < 4; i++) {
    test_assert(dev_qwstpad_set_leds(pad, (uint8_t)(1u << i)));
    test_assert(dev_tca9555_read(pins, &value));
    test_assert((value & all) == (all & ~led_pins[i]));
    sys_sleep_ms(150);
  }
  test_assert(dev_qwstpad_set_leds(pad, 0));
  test_assert(dev_tca9555_read(pins, &value) && (value & all) == all);
  dev_tca9555_deinit(pins);
  test_assert(!dev_qwstpad_buttons(NULL, &buttons) && !dev_qwstpad_set_leds(NULL, 0));

  // As a HID device, polled for a while: nothing's pressed, so nothing's sent
  sys_event_queue_t *queue = sys_event_queue_init(8);
  test_assert(queue != NULL);
  hid_t *hid = hid_init(queue);
  test_assert(hid != NULL);
  dev_qwstpad_config_t config = {.repeat_interval_ms = 100};
  hid_device_t *hid_device = dev_qwstpad_register_hid(hid, pad, &config, NULL);
  test_assert(hid_device != NULL && hid_device_handle(hid_device) == pad);
  int events = 0;
  for (int i = 0; i < 30; i++) {
    hid_poll(hid);
    sys_event_t event;
    while ((event = sys_event_queue_try_pop(queue)) != NULL) {
      if (hid_event_owned(hid, event)) {
        events++;
        hid_event_free((hid_event_t *)event);
      }
    }
    sys_sleep_ms(10);
  }
  test_assert(events == 0);
  test_assert(hid_deregister(hid, hid_device));
  test_assert(dev_qwstpad_register_hid(hid, NULL, NULL, NULL) == NULL);
  hid_deinit(hid);
  sys_event_queue_deinit(queue);

  dev_qwstpad_deinit(pad);
  dev_qwstpad_deinit(NULL);
}

test_main_hw(0) {
  hw_deviceio_t *device = _find();
  if (device == NULL) {
    sys_printf("[dev_qwstpad] no Qw/ST Pad on the default I2C bus\n");
    return;
  }
  _test_tca9555(device);
  _test_pad(device);
  hw_deviceio_deinit(device);
}

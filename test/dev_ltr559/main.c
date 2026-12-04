#include <picofuse/dev.h>
#include <picofuse/hid.h>
#include <picofuse/hw.h>
#include <picofuse/sys.h>
#include <string.h>
#include <test/test.h>

// An LTR559 on the default I2C bus, such as on Pimoroni's Multi-Sensor Stick.
// Without one, it passes having done nothing. What it sees isn't known, so
// readings are only checked to be in range.

static void _test_values(const dev_ltr559_data_t *data) {
  test_assert(data->lux >= 0.0f && data->lux <= 64000.0f);
  test_assert(data->proximity <= 2047);
}

test_main_hw(0) {
  test_assert(dev_ltr559_init(NULL, NULL) == NULL);
  test_assert(dev_ltr559_part_id(NULL) == 0);
  test_assert(dev_ltr559_read(NULL, NULL) == false);
  dev_ltr559_deinit(NULL);

  // How often it measures: the first of 50, 100, 200 or 500 ms which is at
  // least the integration time
  test_assert(dev_ltr559_measurement_interval_ms(NULL) == 100);
  dev_ltr559_config_t config;
  dev_ltr559_default_config(&config);
  config.integration = dev_ltr559_integration_50ms;
  test_assert(dev_ltr559_measurement_interval_ms(&config) == 50);
  config.integration = dev_ltr559_integration_150ms;
  test_assert(dev_ltr559_measurement_interval_ms(&config) == 200);
  config.integration = dev_ltr559_integration_400ms;
  test_assert(dev_ltr559_measurement_interval_ms(&config) == 500);

  if (hw_i2c_count() == 0) {
    return;
  }
  hw_deviceio_t *device = hw_i2c_init_default(DEV_LTR559_I2C_ADDR);
  test_assert(device != NULL);
  dev_ltr559_t *ltr559 = hw_i2c_detect(device, DEV_LTR559_I2C_ADDR)
                             ? dev_ltr559_init(device, NULL)
                             : NULL;
  if (ltr559 == NULL) {
    sys_printf("[dev_ltr559] no LTR559 on the default I2C bus\n");
    hw_deviceio_deinit(device);
    return;
  }
  uint8_t part_id = dev_ltr559_part_id(ltr559);
  sys_printf("[dev_ltr559] part_id=0x%02X\n", part_id);
  test_assert((part_id & 0xF0) == DEV_LTR559_PART_ID);

  // A few readings in a row, each a new measurement
  for (int i = 0; i < 5; i++) {
    dev_ltr559_data_t data = {0};
    test_assert(dev_ltr559_read(ltr559, &data));
    sys_printf("[dev_ltr559] [%d] lux=%.2f ch0=%u ch1=%u proximity=%u\n", i,
               (double)data.lux, data.ch0, data.ch1, data.proximity);
    _test_values(&data);
  }

  // A reserved gain isn't taken, and without proximity, it's 0
  dev_ltr559_deinit(ltr559);
  dev_ltr559_default_config(&config);
  config.gain = (dev_ltr559_gain_t)4;
  test_assert(dev_ltr559_init(device, &config) == NULL);
  dev_ltr559_default_config(&config);
  config.proximity = false;
  config.integration = dev_ltr559_integration_50ms;
  ltr559 = dev_ltr559_init(device, &config);
  test_assert(ltr559 != NULL);
  dev_ltr559_data_t data = {0};
  test_assert(dev_ltr559_read(ltr559, &data));
  sys_printf("[dev_ltr559] 50ms lux=%.2f proximity=%u\n", (double)data.lux,
             data.proximity);
  _test_values(&data);
  test_assert(data.proximity == 0);
  dev_ltr559_deinit(ltr559);
  ltr559 = dev_ltr559_init(device, NULL);
  test_assert(ltr559 != NULL);

  // dev_ltr559_register_hid(): a sample every 500ms, published as metrics
  sys_event_queue_t *queue = sys_event_queue_init(16);
  test_assert(queue != NULL);
  hid_t *instance = hid_init(queue);
  test_assert(instance != NULL);
  test_assert(dev_ltr559_register_hid(instance, NULL, 0, NULL) == NULL);

  int sentinel = 0;
  hid_device_t *hid = dev_ltr559_register_hid(instance, ltr559, 500, &sentinel);
  test_assert(hid != NULL);
  const char *name = NULL;
  hid_class_t hid_class = hid_class_unknown;
  test_assert(hid_device_info(hid, &name, NULL, NULL, &hid_class));
  test_assert_strequal(name, "ltr559");
  test_assert(hid_class == hid_class_sensor);
  test_assert(hid_device_handle(hid) == ltr559);
  test_assert(hid_device_userdata(hid) == &sentinel);

  // Two samples' metrics, within three seconds, each polled without waiting
  int lights = 0, proximities = 0;
  uint64_t longest_poll_ms = 0, first_ms = 0, second_ms = 0;
  for (int i = 0; i < 300 && lights < 2; i++) {
    uint64_t before = sys_timestamp_ms();
    hid_poll(instance);
    uint64_t took = sys_timestamp_ms() - before;
    longest_poll_ms = took > longest_poll_ms ? took : longest_poll_ms;
    hid_event_t *event;
    while ((event = (hid_event_t *)sys_event_queue_try_pop(queue)) != NULL) {
      test_assert(event->type == hid_event_type_metric);
      test_assert(event->device == hid);
      test_assert(event->data.metric.userdata == &sentinel);
      const char *metric = event->data.metric.name;
      float value = event->data.metric.value;
      sys_printf("[dev_ltr559] hid %s=%.2f%s\n", metric, (double)value,
                 event->data.metric.unit);
      if (strcmp(metric, "light") == 0) {
        test_assert_strequal(event->data.metric.unit, "lux");
        test_assert(value >= 0.0f && value <= 64000.0f);
        lights++;
        if (lights == 1) {
          first_ms = sys_timestamp_ms();
        } else {
          second_ms = sys_timestamp_ms();
        }
      } else {
        test_assert_strequal(metric, "proximity");
        test_assert(value >= 0.0f && value <= 2047.0f);
        proximities++;
      }
      hid_event_free(event);
    }
    sys_sleep_ms(10);
  }
  sys_printf("[dev_ltr559] hid samples=%d apart=%llums longest poll=%llums\n",
             lights, (unsigned long long)(second_ms - first_ms),
             (unsigned long long)longest_poll_ms);
  test_assert(lights == 2 && proximities == 2);
  test_assert(longest_poll_ms < 20);

  // The interval asked for, within this loop's own 10ms between polls
  test_assert(second_ms - first_ms >= 480 && second_ms - first_ms <= 530);

  test_assert(hid_deregister(instance, hid));
  hid_deinit(instance);
  sys_event_queue_deinit(queue);

  dev_ltr559_deinit(ltr559);
  hw_deviceio_deinit(device);
}

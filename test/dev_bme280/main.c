#include <picofuse/dev.h>
#include <picofuse/hid.h>
#include <picofuse/hw.h>
#include <picofuse/sys.h>
#include <string.h>
#include <test/test.h>

// A BME280 or BMP280 at either address on the default I2C bus, such as on
// Pimoroni's Multi-Sensor Stick. Without one, it passes having done nothing.

static const uint8_t _addresses[] = {DEV_BME280_I2C_ADDR_PRIMARY,
                                     DEV_BME280_I2C_ADDR_SECONDARY};

static dev_bme280_t *_find(hw_deviceio_t **device_out) {
  if (hw_i2c_count() == 0) {
    return NULL;
  }
  for (size_t i = 0; i < sizeof(_addresses); i++) {
    hw_deviceio_t *device = hw_i2c_init_default(_addresses[i]);
    if (device == NULL) {
      continue;
    }
    dev_bme280_t *bme280 = hw_i2c_detect(device, _addresses[i])
                               ? dev_bme280_init(device, NULL)
                               : NULL;
    if (bme280 != NULL) {
      *device_out = device;
      return bme280;
    }
    hw_deviceio_deinit(device);
  }
  return NULL;
}

// The datasheet's operating ranges: -40 to 85 C, 300 to 1100 hPa, 0 to 100 %
static void _test_values(const dev_bme280_data_t *data, bool humidity) {
  test_assert(data->temperature_c >= -40.0f && data->temperature_c <= 85.0f);
  test_assert(data->pressure_pa >= 30000.0f && data->pressure_pa <= 110000.0f);
  if (humidity) {
    test_assert(data->humidity_pct >= 0.0f && data->humidity_pct <= 100.0f);
  } else {
    test_assert(data->humidity_pct == 0.0f);
  }
}

test_main_hw(0) {
  test_assert(dev_bme280_init(NULL, NULL) == NULL);
  test_assert(dev_bme280_chip_id(NULL) == 0);
  test_assert(dev_bme280_read(NULL, NULL) == false);
  dev_bme280_deinit(NULL);

  // 1.25 + 2.3 + 2.875 + 2.875 ms, rounded up
  test_assert(dev_bme280_measurement_duration_ms(NULL) == 10);
  dev_bme280_config_t config;
  dev_bme280_default_config(&config);
  config.os_temp = dev_bme280_oversampling_16x;
  config.os_press = dev_bme280_oversampling_16x;
  config.os_hum = dev_bme280_oversampling_16x;
  test_assert(dev_bme280_measurement_duration_ms(&config) == 113);

  hw_deviceio_t *device = NULL;
  dev_bme280_t *bme280 = _find(&device);
  if (bme280 == NULL) {
    sys_printf("[dev_bme280] no BME280 or BMP280 on the default I2C bus\n");
    return;
  }
  uint8_t chip_id = dev_bme280_chip_id(bme280);
  bool humidity = chip_id == DEV_BME280_CHIP_ID;
  sys_printf("[dev_bme280] chip_id=0x%02X\n", chip_id);
  test_assert(chip_id == DEV_BME280_CHIP_ID || chip_id == DEV_BMP280_CHIP_ID);

  // A few readings in a row
  for (int i = 0; i < 5; i++) {
    dev_bme280_data_t data = {0};
    test_assert(dev_bme280_read(bme280, &data));
    sys_printf(
        "[dev_bme280] [%d] temperature=%.2fC pressure=%.1fPa humidity=%.2f%%\n",
        i, (double)data.temperature_c, (double)data.pressure_pa,
        (double)data.humidity_pct);
    _test_values(&data, humidity);
    sys_sleep_ms(100);
  }

  // Pressure skipped, and the filter on, which apply after a new init
  dev_bme280_deinit(bme280);
  dev_bme280_default_config(&config);
  config.os_press = dev_bme280_oversampling_skip;
  config.iir_filter = dev_bme280_iir_filter_4;
  bme280 = dev_bme280_init(device, &config);
  test_assert(bme280 != NULL);
  dev_bme280_data_t skipped = {0};
  test_assert(dev_bme280_read(bme280, &skipped));
  test_assert(skipped.pressure_pa == 0.0f);
  test_assert(skipped.temperature_c >= -40.0f &&
              skipped.temperature_c <= 85.0f);
  dev_bme280_deinit(bme280);
  bme280 = dev_bme280_init(device, NULL);
  test_assert(bme280 != NULL);

  // dev_bme280_register_hid(): a sample every 500ms, published as metrics
  sys_event_queue_t *queue = sys_event_queue_init(16);
  test_assert(queue != NULL);
  hid_t *instance = hid_init(queue);
  test_assert(instance != NULL);
  test_assert(dev_bme280_register_hid(instance, NULL, 0, NULL) == NULL);

  int sentinel = 0;
  hid_device_t *hid = dev_bme280_register_hid(instance, bme280, 500, &sentinel);
  test_assert(hid != NULL);
  const char *name = NULL;
  hid_class_t hid_class = hid_class_unknown;
  test_assert(hid_device_info(hid, &name, NULL, NULL, &hid_class));
  test_assert_strequal(name, humidity ? "bme280" : "bmp280");
  test_assert(hid_class == hid_class_sensor);
  test_assert(hid_device_handle(hid) == bme280);
  test_assert(hid_device_userdata(hid) == &sentinel);

  // Two samples' metrics, within three seconds, each polled without waiting
  // for the sensor
  int temps = 0, pressures = 0, humidities = 0;
  uint64_t longest_poll_ms = 0, first_ms = 0, second_ms = 0;
  for (int i = 0; i < 300 && temps < 2; i++) {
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
      sys_printf("[dev_bme280] hid %s=%.2f%s\n", metric, (double)value,
                 event->data.metric.unit);
      if (strcmp(metric, "temp") == 0) {
        test_assert(value >= -40.0f && value <= 85.0f);
        temps++;
        if (temps == 1) {
          first_ms = sys_timestamp_ms();
        } else {
          second_ms = sys_timestamp_ms();
        }
      } else if (strcmp(metric, "pressure") == 0) {
        test_assert(value >= 30000.0f && value <= 110000.0f);
        pressures++;
      } else {
        test_assert_strequal(metric, "humidity");
        test_assert(value >= 0.0f && value <= 100.0f);
        humidities++;
      }
      hid_event_free(event);
    }
    sys_sleep_ms(10);
  }
  sys_printf("[dev_bme280] hid samples=%d apart=%llums longest poll=%llums\n",
             temps, (unsigned long long)(second_ms - first_ms),
             (unsigned long long)longest_poll_ms);
  test_assert(temps == 2 && pressures == 2 && humidities == (humidity ? 2 : 0));
  test_assert(longest_poll_ms < 20);

  // The interval asked for, within this loop's own 10ms between polls
  test_assert(second_ms - first_ms >= 480 && second_ms - first_ms <= 530);

  test_assert(hid_deregister(instance, hid));
  hid_deinit(instance);
  sys_event_queue_deinit(queue);

  dev_bme280_deinit(bme280);
  hw_deviceio_deinit(device);
}

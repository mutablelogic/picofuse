#include <math.h>
#include <picofuse/dev.h>
#include <picofuse/hid.h>
#include <picofuse/hw.h>
#include <picofuse/sys.h>
#include <string.h>
#include <test/test.h>

// An LSM6DS3TR-C at either address on the default I2C bus, such as on
// Pimoroni's Multi-Sensor Stick, which is still. Without one, it passes having
// done nothing. Still, it measures 1 g, which way up it is, and no rotation.

static const uint8_t _addresses[] = {DEV_LSM6DS3_I2C_ADDR_PRIMARY,
                                     DEV_LSM6DS3_I2C_ADDR_SECONDARY};

static dev_lsm6ds3_t *_find(hw_deviceio_t **device_out) {
  if (hw_i2c_count() == 0) {
    return NULL;
  }
  for (size_t i = 0; i < sizeof(_addresses); i++) {
    hw_deviceio_t *device = hw_i2c_init_default(_addresses[i]);
    if (device == NULL) {
      continue;
    }
    dev_lsm6ds3_t *lsm6ds3 = hw_i2c_detect(device, _addresses[i])
                                 ? dev_lsm6ds3_init(device, NULL)
                                 : NULL;
    if (lsm6ds3 != NULL) {
      *device_out = device;
      return lsm6ds3;
    }
    hw_deviceio_deinit(device);
  }
  return NULL;
}

static float _magnitude(const float v[3]) {
  return sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
}

test_main_hw(0) {
  test_assert(dev_lsm6ds3_init(NULL, NULL) == NULL);
  test_assert(dev_lsm6ds3_who_am_i(NULL) == 0);
  test_assert(dev_lsm6ds3_read(NULL, NULL) == false);
  dev_lsm6ds3_deinit(NULL);

  // The slower sensor's period, rounded up
  test_assert(dev_lsm6ds3_measurement_interval_ms(NULL) == 10);
  dev_lsm6ds3_config_t config;
  dev_lsm6ds3_default_config(&config);
  config.gyro_rate = dev_lsm6ds3_rate_12_5hz;
  test_assert(dev_lsm6ds3_measurement_interval_ms(&config) == 80);
  config.gyro_rate = dev_lsm6ds3_rate_off;
  config.accel_rate = dev_lsm6ds3_rate_26hz;
  test_assert(dev_lsm6ds3_measurement_interval_ms(&config) == 39);
  config.accel_rate = dev_lsm6ds3_rate_off;
  test_assert(dev_lsm6ds3_measurement_interval_ms(&config) == 0);

  hw_deviceio_t *device = NULL;
  dev_lsm6ds3_t *lsm6ds3 = _find(&device);
  if (lsm6ds3 == NULL) {
    sys_printf("[dev_lsm6ds3] no LSM6DS3TR-C on the default I2C bus\n");
    return;
  }
  uint8_t who_am_i = dev_lsm6ds3_who_am_i(lsm6ds3);
  sys_printf("[dev_lsm6ds3] who_am_i=0x%02X\n", who_am_i);
  test_assert(who_am_i == DEV_LSM6DS3_WHO_AM_I);

  // A few readings in a row, each a new measurement
  for (int i = 0; i < 5; i++) {
    dev_lsm6ds3_data_t data = {0};
    test_assert(dev_lsm6ds3_read(lsm6ds3, &data));
    sys_printf(
        "[dev_lsm6ds3] [%d] accel=%.3f,%.3f,%.3fg gyro=%.2f,%.2f,%.2fdps "
        "temp=%.2fC\n",
        i, (double)data.accel_g[0], (double)data.accel_g[1],
        (double)data.accel_g[2], (double)data.gyro_dps[0],
        (double)data.gyro_dps[1], (double)data.gyro_dps[2],
        (double)data.temperature_c);
    float g = _magnitude(data.accel_g);
    test_assert(g > 0.9f && g < 1.1f);
    test_assert(_magnitude(data.gyro_dps) < 10.0f);
    test_assert(data.temperature_c >= -40.0f && data.temperature_c <= 85.0f);
  }

  // Both off isn't taken, and with the gyroscope off, and another range, it's
  // 0, and acceleration's still 1 g
  dev_lsm6ds3_deinit(lsm6ds3);
  test_assert(dev_lsm6ds3_init(device, &config) == NULL);
  dev_lsm6ds3_default_config(&config);
  config.gyro_rate = dev_lsm6ds3_rate_off;
  config.accel_range = dev_lsm6ds3_accel_8g;
  lsm6ds3 = dev_lsm6ds3_init(device, &config);
  test_assert(lsm6ds3 != NULL);
  dev_lsm6ds3_data_t data = {0};
  test_assert(dev_lsm6ds3_read(lsm6ds3, &data));
  sys_printf("[dev_lsm6ds3] 8g accel=%.3fg gyro=%.2fdps\n",
             (double)_magnitude(data.accel_g),
             (double)_magnitude(data.gyro_dps));
  test_assert(_magnitude(data.accel_g) > 0.9f &&
              _magnitude(data.accel_g) < 1.1f);
  test_assert(_magnitude(data.gyro_dps) == 0.0f);
  dev_lsm6ds3_deinit(lsm6ds3);
  lsm6ds3 = dev_lsm6ds3_init(device, NULL);
  test_assert(lsm6ds3 != NULL);

  // dev_lsm6ds3_register_hid(): a sample every 500ms, published as metrics
  sys_event_queue_t *queue = sys_event_queue_init(16);
  test_assert(queue != NULL);
  hid_t *instance = hid_init(queue);
  test_assert(instance != NULL);
  test_assert(dev_lsm6ds3_register_hid(instance, NULL, 0, NULL) == NULL);

  int sentinel = 0;
  hid_device_t *hid =
      dev_lsm6ds3_register_hid(instance, lsm6ds3, 500, &sentinel);
  test_assert(hid != NULL);
  const char *name = NULL;
  hid_class_t hid_class = hid_class_unknown;
  test_assert(hid_device_info(hid, &name, NULL, NULL, &hid_class));
  test_assert_strequal(name, "lsm6ds3");
  test_assert(hid_class == hid_class_sensor);
  test_assert(hid_device_handle(hid) == lsm6ds3);
  test_assert(hid_device_userdata(hid) == &sentinel);

  // Two samples' metrics, within three seconds, each polled without waiting
  int temps = 0, accels = 0, gyros = 0;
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
      const char *unit = event->data.metric.unit;
      float value = event->data.metric.value;
      sys_printf("[dev_lsm6ds3] hid %s=%.3f%s\n", metric, (double)value, unit);
      if (strcmp(metric, "temp") == 0) {
        test_assert(value >= -40.0f && value <= 85.0f);
        temps++;
        if (temps == 1) {
          first_ms = sys_timestamp_ms();
        } else {
          second_ms = sys_timestamp_ms();
        }
      } else if (strncmp(metric, "accel_", 6) == 0) {
        test_assert_strequal(unit, "g");
        test_assert(value >= -1.1f && value <= 1.1f);
        accels++;
      } else {
        test_assert(strncmp(metric, "gyro_", 5) == 0);
        test_assert_strequal(unit, "dps");
        test_assert(value > -10.0f && value < 10.0f);
        gyros++;
      }
      hid_event_free(event);
    }
    sys_sleep_ms(10);
  }
  sys_printf("[dev_lsm6ds3] hid samples=%d apart=%llums longest poll=%llums\n",
             temps, (unsigned long long)(second_ms - first_ms),
             (unsigned long long)longest_poll_ms);
  test_assert(temps == 2 && accels == 6 && gyros == 6);
  test_assert(longest_poll_ms < 20);

  // The interval asked for, within this loop's own 10ms between polls
  test_assert(second_ms - first_ms >= 480 && second_ms - first_ms <= 530);

  test_assert(hid_deregister(instance, hid));
  hid_deinit(instance);
  sys_event_queue_deinit(queue);

  dev_lsm6ds3_deinit(lsm6ds3);
  hw_deviceio_deinit(device);
}

#include <picofuse/dev.h>
#include <picofuse/hid.h>
#include <picofuse/hw.h>
#include <picofuse/sys.h>
#include <string.h>
#include <test/test.h>

static dev_bme680_t *_try_i2c(uint8_t addr, hw_deviceio_t **device_out) {
  if (hw_i2c_count() == 0) {
    return NULL;
  }

  hw_deviceio_t *device = hw_i2c_init_default(addr);
  if (device == NULL) {
    return NULL;
  }
  if (!hw_i2c_detect(device, addr)) {
    hw_deviceio_deinit(device);
    return NULL;
  }

  dev_bme680_t *bme680 = dev_bme680_init(device, NULL);
  if (bme680 == NULL) {
    // Something acked the bus scan but didn't validate as a BME680.
    hw_deviceio_deinit(device);
    return NULL;
  }

  *device_out = device;
  return bme680;
}

static dev_bme680_t *_try_spi(hw_deviceio_t **device_out) {
  if (hw_spi_count() == 0) {
    return NULL;
  }

  hw_deviceio_t *device = hw_spi_init_default(1000000, NULL);
  if (device == NULL) {
    return NULL;
  }

  dev_bme680_t *bme680 = dev_bme680_init(device, NULL);
  if (bme680 == NULL) {
    hw_deviceio_deinit(device);
    return NULL;
  }

  *device_out = device;
  return bme680;
}

test_main_hw(0) {
  hw_deviceio_t *device = NULL;
  dev_bme680_t *bme680 = _try_i2c(DEV_BME680_I2C_ADDR_PRIMARY, &device);
  if (bme680 == NULL) {
    bme680 = _try_i2c(DEV_BME680_I2C_ADDR_SECONDARY, &device);
  }
  if (bme680 == NULL) {
    bme680 = _try_spi(&device);
  }

  if (bme680 == NULL) {
    sys_printf("[dev_bme680] no BME680 detected on I2C or SPI\n");
    return;
  }

  uint8_t chip_id = dev_bme680_chip_id(bme680);
  sys_printf("[dev_bme680] chip_id=0x%02X\n", chip_id);
  test_assert(chip_id == DEV_BME680_CHIP_ID);

  // A few readings in a row
  for (int i = 0; i < 5; i++) {
    dev_bme680_data_t data = {0};
    test_assert(dev_bme680_read(bme680, &data));
    sys_printf(
        "[dev_bme680] [%d] temperature=%.2fC pressure=%.1fPa humidity=%.2f%% "
        "gas=%.1fohm\n",
        i, (double)data.temperature_c, (double)data.pressure_pa,
        (double)data.humidity_pct, (double)data.gas_resistance_ohms);

    // BME680 datasheet operating ranges: -40..85C, 300..1100hPa
    // (30000..110000Pa), 0..100%RH. Gas resistance has no documented bound -
    // just check it's non-negative, mostly to guard against a NaN/inf
    // slipping through the compensation math undetected.
    test_assert(data.temperature_c >= -40.0f && data.temperature_c <= 85.0f);
    test_assert(data.pressure_pa >= 30000.0f && data.pressure_pa <= 110000.0f);
    test_assert(data.humidity_pct >= 0.0f && data.humidity_pct <= 100.0f);
    test_assert(data.gas_resistance_ohms >= 0.0f);

    sys_sleep_ms(500);
  }

  // dev_bme680_register_hid(): a sample every 500ms (the least, with the
  // default heater, is its duration and a margin), published as metrics
  sys_event_queue_t *queue = sys_event_queue_init(16);
  test_assert(queue != NULL);
  hid_t *instance = hid_init(queue);
  test_assert(instance != NULL);
  test_assert(dev_bme680_register_hid(instance, NULL, 0, NULL) == NULL);

  int sentinel = 0;
  hid_device_t *hid = dev_bme680_register_hid(instance, bme680, 500, &sentinel);
  test_assert(hid != NULL);
  const char *name = NULL;
  hid_class_t hid_class = hid_class_unknown;
  test_assert(hid_device_info(hid, &name, NULL, NULL, &hid_class));
  test_assert_strequal(name, "bme680");
  test_assert(hid_class == hid_class_sensor);
  test_assert(hid_device_handle(hid) == bme680);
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
      sys_printf("[dev_bme680] hid %s=%.2f%s\n", metric, (double)value,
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
      } else if (strcmp(metric, "humidity") == 0) {
        test_assert(value >= 0.0f && value <= 100.0f);
        humidities++;
      } else {
        test_assert_strequal(metric, "gas");
        test_assert(value > 0.0f);
      }
      hid_event_free(event);
    }
    sys_sleep_ms(10);
  }
  sys_printf("[dev_bme680] hid samples=%d apart=%llums longest poll=%llums\n",
             temps, (unsigned long long)(second_ms - first_ms),
             (unsigned long long)longest_poll_ms);
  test_assert(temps == 2 && pressures == 2 && humidities == 2);
  test_assert(longest_poll_ms < 20);

  // The interval asked for, within this loop's own 10ms between polls, not
  // rounded up to a measurement's duration
  test_assert(second_ms - first_ms >= 480 && second_ms - first_ms <= 530);

  test_assert(hid_deregister(instance, hid));
  hid_deinit(instance);
  sys_event_queue_deinit(queue);

  dev_bme680_deinit(bme680);
  hw_deviceio_deinit(device);
}

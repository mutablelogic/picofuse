#include "../../hid/private.h"
#include "private.h"
#include <picofuse/dev/bme280.h>
#include <picofuse/hid.h>

///////////////////////////////////////////////////////////////////////////////
// CALLBACKS

static bool _dev_bme280_hid_start(void *handle) {
  return _dev_bme280_start(handle);
}

// Every metric it has is tried, and it's queued if any was
static _hid_sample_t _dev_bme280_hid_fetch(void *handle, hid_device_t *device) {
  dev_bme280_data_t data;
  int fetched = _dev_bme280_fetch(handle, &data);
  if (fetched <= 0) {
    return fetched == 0 ? _hid_sample_pending : _hid_sample_failed;
  }
  bool queued =
      hid_event_queue_metric_float(device, "temp", "C", data.temperature_c);
  if (_dev_bme280_has_pressure(handle)) {
    queued |= hid_event_queue_metric_float(device, "pressure", "Pa",
                                           data.pressure_pa);
  }
  if (_dev_bme280_has_humidity(handle)) {
    queued |= hid_event_queue_metric_float(device, "humidity", "%",
                                           data.humidity_pct);
  }
  return queued ? _hid_sample_queued : _hid_sample_failed;
}

static const _hid_sampler_t _dev_bme280_hid_sampler = {
    .start = _dev_bme280_hid_start,
    .fetch = _dev_bme280_hid_fetch,
};

///////////////////////////////////////////////////////////////////////////////
// METHODS

hid_device_t *dev_bme280_register_hid(hid_t *instance, dev_bme280_t *bme280,
                                      uint32_t interval_ms, void *userdata) {
  if (bme280 == NULL) {
    return NULL;
  }
  const char *name =
      dev_bme280_chip_id(bme280) == DEV_BMP280_CHIP_ID ? "bmp280" : "bme280";
  return _hid_register_sampler(instance, name, bme280, &_dev_bme280_hid_sampler,
                               interval_ms, _dev_bme280_duration_ms(bme280),
                               userdata);
}

#include "../../hid/private.h"
#include "private.h"
#include <picofuse/dev/bme680.h>
#include <picofuse/hid.h>

///////////////////////////////////////////////////////////////////////////////
// CALLBACKS

static bool _dev_bme680_hid_start(void *handle) {
  return _dev_bme680_start(handle);
}

// Every metric's tried, and it's queued if any was
static _hid_sample_t _dev_bme680_hid_fetch(void *handle, hid_device_t *device) {
  dev_bme680_data_t data;
  int fetched = _dev_bme680_fetch(handle, &data);
  if (fetched <= 0) {
    return fetched == 0 ? _hid_sample_pending : _hid_sample_failed;
  }
  bool queued =
      hid_event_queue_metric_float(device, "temp", "C", data.temperature_c);
  queued |=
      hid_event_queue_metric_float(device, "pressure", "Pa", data.pressure_pa);
  queued |=
      hid_event_queue_metric_float(device, "humidity", "%", data.humidity_pct);
  if (data.gas_resistance_ohms > 0.0f) {
    queued |= hid_event_queue_metric_float(device, "gas", "ohm",
                                           data.gas_resistance_ohms);
  }
  return queued ? _hid_sample_queued : _hid_sample_failed;
}

static const _hid_sampler_t _dev_bme680_hid_sampler = {
    .start = _dev_bme680_hid_start,
    .fetch = _dev_bme680_hid_fetch,
};

///////////////////////////////////////////////////////////////////////////////
// METHODS

hid_device_t *dev_bme680_register_hid(hid_t *instance, dev_bme680_t *bme680,
                                      uint32_t interval_ms, void *userdata) {
  if (bme680 == NULL) {
    return NULL;
  }
  return _hid_register_sampler(instance, "bme680", bme680,
                               &_dev_bme680_hid_sampler, interval_ms,
                               _dev_bme680_duration_ms(bme680), userdata);
}

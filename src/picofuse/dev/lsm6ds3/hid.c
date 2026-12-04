#include "../../hid/private.h"
#include "private.h"
#include <picofuse/dev/lsm6ds3.h>
#include <picofuse/hid.h>

///////////////////////////////////////////////////////////////////////////////
// CALLBACKS

static const char *const _dev_lsm6ds3_accel_names[3] = {"accel_x", "accel_y",
                                                        "accel_z"};
static const char *const _dev_lsm6ds3_gyro_names[3] = {"gyro_x", "gyro_y",
                                                       "gyro_z"};

// It measures on its own, so a sample waits for a new measurement, and every
// metric's tried, and it's queued if any was
static _hid_sample_t _dev_lsm6ds3_hid_fetch(void *handle,
                                            hid_device_t *device) {
  dev_lsm6ds3_data_t data;
  int fetched = _dev_lsm6ds3_fetch(handle, &data);
  if (fetched <= 0) {
    return fetched == 0 ? _hid_sample_pending : _hid_sample_failed;
  }
  bool accel = _dev_lsm6ds3_has_accel(handle);
  bool gyro = _dev_lsm6ds3_has_gyro(handle);
  bool queued = false;
  for (size_t i = 0; i < 3; i++) {
    if (accel) {
      queued |= hid_event_queue_metric_float(
          device, _dev_lsm6ds3_accel_names[i], "g", data.accel_g[i]);
    }
    if (gyro) {
      queued |= hid_event_queue_metric_float(device, _dev_lsm6ds3_gyro_names[i],
                                             "dps", data.gyro_dps[i]);
    }
  }
  queued |=
      hid_event_queue_metric_float(device, "temp", "C", data.temperature_c);
  return queued ? _hid_sample_queued : _hid_sample_failed;
}

static const _hid_sampler_t _dev_lsm6ds3_hid_sampler = {
    .start = NULL,
    .fetch = _dev_lsm6ds3_hid_fetch,
};

///////////////////////////////////////////////////////////////////////////////
// METHODS

hid_device_t *dev_lsm6ds3_register_hid(hid_t *instance, dev_lsm6ds3_t *lsm6ds3,
                                       uint32_t interval_ms, void *userdata) {
  if (lsm6ds3 == NULL) {
    return NULL;
  }
  return _hid_register_sampler(instance, "lsm6ds3", lsm6ds3,
                               &_dev_lsm6ds3_hid_sampler, interval_ms,
                               _dev_lsm6ds3_interval_ms(lsm6ds3), userdata);
}

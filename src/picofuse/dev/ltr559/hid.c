#include "../../hid/private.h"
#include "private.h"
#include <picofuse/dev/ltr559.h>
#include <picofuse/hid.h>

///////////////////////////////////////////////////////////////////////////////
// CALLBACKS

// It measures on its own, so a sample waits for a new measurement, and every
// metric's tried, and it's queued if any was
static _hid_sample_t _dev_ltr559_hid_fetch(void *handle, hid_device_t *device) {
  dev_ltr559_data_t data;
  int fetched = _dev_ltr559_fetch(handle, &data);
  if (fetched <= 0) {
    return fetched == 0 ? _hid_sample_pending : _hid_sample_failed;
  }
  bool queued = hid_event_queue_metric_float(device, "light", "lux", data.lux);
  if (_dev_ltr559_has_proximity(handle)) {
    queued |= hid_event_queue_metric_float(device, "proximity", "",
                                           (float)data.proximity);
  }
  return queued ? _hid_sample_queued : _hid_sample_failed;
}

static const _hid_sampler_t _dev_ltr559_hid_sampler = {
    .start = NULL,
    .fetch = _dev_ltr559_hid_fetch,
};

///////////////////////////////////////////////////////////////////////////////
// METHODS

hid_device_t *dev_ltr559_register_hid(hid_t *instance, dev_ltr559_t *ltr559,
                                      uint32_t interval_ms, void *userdata) {
  if (ltr559 == NULL) {
    return NULL;
  }
  return _hid_register_sampler(instance, "ltr559", ltr559,
                               &_dev_ltr559_hid_sampler, interval_ms,
                               _dev_ltr559_interval_ms(ltr559), userdata);
}

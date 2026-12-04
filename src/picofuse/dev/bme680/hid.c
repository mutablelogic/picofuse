#include "../../hid/private.h"
#include "private.h"
#include <picofuse/dev/bme680.h>
#include <picofuse/hid.h>
#include <picofuse/sys.h>
#include <string.h>

// The interval between samples when the caller passes 0, as hid_register_adc()'s
#define BME680_HID_DEFAULT_INTERVAL_MS 5000u

// The shortest poll, while a measurement is waited for
#define BME680_HID_MIN_POLL_MS 10u

///////////////////////////////////////////////////////////////////////////////
// TYPES

// Overlaid onto hid_device_t.context, with the handle first, for
// hid_device_handle()
typedef struct {
  dev_bme680_t *bme680;
  uint64_t started_ms;  // when the last measurement was started, or 0
  uint32_t interval_ms; // between the starts of samples
  uint32_t duration_ms; // how long a measurement takes
  bool measuring;       // one's been started, and not yet fetched
} _dev_bme680_hid_ctx_t;

_Static_assert(sizeof(_dev_bme680_hid_ctx_t) <= HID_DEVICE_CONTEXT_SIZE,
               "_dev_bme680_hid_ctx_t must fit in hid_device_t.context - see "
               "HID_DEVICE_CONTEXT_SIZE");

///////////////////////////////////////////////////////////////////////////////
// CALLBACKS

// Polled about as often as a measurement takes: starts one when a sample's
// due, and fetches it on a later poll once it's done, so a poll never waits
// for the sensor. A measurement which isn't done in time is given up on, and
// the next sample's started when it's due.
static bool _dev_bme680_hid_read(hid_device_t *device, void *userdata) {
  (void)userdata;
  _dev_bme680_hid_ctx_t *ctx = (_dev_bme680_hid_ctx_t *)device->context;
  uint64_t now = sys_timestamp_ms();

  if (!ctx->measuring) {
    if (ctx->started_ms != 0 && now - ctx->started_ms < ctx->interval_ms) {
      return false;
    }
    if (!_dev_bme680_start(ctx->bme680)) {
      return false;
    }
    ctx->started_ms = now;
    ctx->measuring = true;
    return false;
  }
  if (now - ctx->started_ms < ctx->duration_ms) {
    return false;
  }

  dev_bme680_data_t data;
  int fetched = _dev_bme680_fetch(ctx->bme680, &data);
  if (fetched == 0 &&
      now - ctx->started_ms < ctx->duration_ms + BME680_MEAS_POLL_MARGIN_MS) {
    return false;
  }
  ctx->measuring = false;
  if (fetched <= 0) {
    return false;
  }

  bool queued = hid_event_queue_metric_float(device, "temp", "C", data.temperature_c);
  queued = hid_event_queue_metric_float(device, "pressure", "Pa", data.pressure_pa) && queued;
  queued = hid_event_queue_metric_float(device, "humidity", "%", data.humidity_pct) && queued;
  if (data.gas_resistance_ohms > 0.0f) {
    queued = hid_event_queue_metric_float(device, "gas", "ohm", data.gas_resistance_ohms) &&
             queued;
  }
  return queued;
}

static const hid_device_callbacks_t _dev_bme680_hid_callbacks = {
    .read = _dev_bme680_hid_read,
};

///////////////////////////////////////////////////////////////////////////////
// METHODS

hid_device_t *dev_bme680_register_hid(hid_t *instance, dev_bme680_t *bme680,
                                      uint32_t interval_ms, void *userdata) {
  if (bme680 == NULL) {
    return NULL;
  }
  uint32_t duration_ms = _dev_bme680_duration_ms(bme680);
  if (interval_ms == 0) {
    interval_ms = BME680_HID_DEFAULT_INTERVAL_MS;
  }
  if (interval_ms < duration_ms + BME680_MEAS_POLL_MARGIN_MS) {
    interval_ms = duration_ms + BME680_MEAS_POLL_MARGIN_MS;
  }
  uint32_t poll_ms = duration_ms < BME680_HID_MIN_POLL_MS ? BME680_HID_MIN_POLL_MS
                                                         : duration_ms;

  hid_device_t *device = hid_register(instance, "bme680", 0, hid_type_other,
                                      hid_class_sensor, poll_ms, userdata,
                                      _dev_bme680_hid_callbacks);
  if (device == NULL) {
    return NULL;
  }
  _dev_bme680_hid_ctx_t *ctx = (_dev_bme680_hid_ctx_t *)device->context;
  memset(ctx, 0, sizeof(*ctx));
  ctx->bme680 = bme680;
  ctx->interval_ms = interval_ms;
  ctx->duration_ms = duration_ms;
  return device;
}

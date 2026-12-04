#include "private.h"
#include <picofuse/hid.h>
#include <picofuse/sys.h>
#include <string.h>

// How often a measurement which isn't done yet is looked at again
#define HID_SAMPLER_POLL_MS 5u

///////////////////////////////////////////////////////////////////////////////
// TYPES

// Overlaid onto hid_device_t.context, with the handle first, for
// hid_device_handle(). Times are the low 32 bits of sys_timestamp_ms(), which
// are only ever subtracted, so they wrap safely.
typedef struct {
  void *handle;
  const _hid_sampler_t *sampler;
  uint32_t started_ms;  // when the last measurement was started
  uint32_t interval_ms; // between the starts of samples
  uint32_t duration_ms; // how long a measurement takes
  bool started;         // a measurement's been started
  bool measuring;       // one's been started, and not yet fetched
} _hid_sampler_ctx_t;

_Static_assert(sizeof(_hid_sampler_ctx_t) <= HID_DEVICE_CONTEXT_SIZE,
               "_hid_sampler_ctx_t must fit in hid_device_t.context - see "
               "HID_DEVICE_CONTEXT_SIZE");

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

// The next poll's in a while, so the interval isn't rounded up to a fixed
// poll's
static void _hid_sampler_next(hid_device_t *device, uint32_t wait_ms) {
  _HID_LOCK();
  device->polling_interval_ms = wait_ms > 0 ? wait_ms : 1u;
  _HID_UNLOCK();
}

///////////////////////////////////////////////////////////////////////////////
// CALLBACKS

// Starts a measurement when a sample's due, and fetches it on a later poll once
// it's done, or on this one if it takes no time. A measurement which isn't done
// in time is given up on, and the next is started when it's due.
static bool _hid_sampler_read(hid_device_t *device, void *userdata) {
  (void)userdata;
  _hid_sampler_ctx_t *ctx = (_hid_sampler_ctx_t *)device->context;
  uint32_t now = (uint32_t)sys_timestamp_ms();

  if (!ctx->measuring) {
    uint32_t elapsed = now - ctx->started_ms;
    if (ctx->started && elapsed < ctx->interval_ms) {
      _hid_sampler_next(device, ctx->interval_ms - elapsed);
      return false;
    }
    if (ctx->sampler->start != NULL && !ctx->sampler->start(ctx->handle)) {
      _hid_sampler_next(device, ctx->interval_ms);
      return false;
    }
    ctx->started_ms = now;
    ctx->started = true;
    ctx->measuring = true;
    if (ctx->duration_ms > 0) {
      _hid_sampler_next(device, ctx->duration_ms);
      return false;
    }
  }

  _hid_sample_t sample = ctx->sampler->fetch(ctx->handle, device);
  uint32_t elapsed = now - ctx->started_ms;
  if (sample == _hid_sample_pending &&
      elapsed < ctx->duration_ms + HID_SAMPLER_MARGIN_MS) {
    _hid_sampler_next(device, HID_SAMPLER_POLL_MS);
    return false;
  }
  ctx->measuring = false;
  _hid_sampler_next(
      device, elapsed < ctx->interval_ms ? ctx->interval_ms - elapsed : 0);
  return sample == _hid_sample_queued;
}

static const hid_device_callbacks_t _hid_sampler_callbacks = {
    .read = _hid_sampler_read,
};

///////////////////////////////////////////////////////////////////////////////
// METHODS

hid_device_t *_hid_register_sampler(hid_t *instance, const char *name,
                                    void *handle, const _hid_sampler_t *sampler,
                                    uint32_t interval_ms, uint32_t duration_ms,
                                    void *userdata) {
  if (handle == NULL || sampler == NULL || sampler->fetch == NULL) {
    return NULL;
  }
  if (interval_ms == 0) {
    interval_ms = HID_SAMPLER_INTERVAL_MS;
  }
  if (interval_ms < duration_ms + HID_SAMPLER_MARGIN_MS) {
    interval_ms = duration_ms + HID_SAMPLER_MARGIN_MS;
  }
  if (interval_ms > HID_SAMPLER_INTERVAL_MAX_MS) {
    interval_ms = HID_SAMPLER_INTERVAL_MAX_MS;
  }

  // Registered without its callbacks, which are published once its context
  // is set, as a poll on another core could otherwise read it half set
  hid_device_t *device =
      hid_register(instance, name, 0, hid_type_other, hid_class_sensor, 0,
                   userdata, (hid_device_callbacks_t){0});
  if (device == NULL) {
    return NULL;
  }
  _hid_sampler_ctx_t *ctx = (_hid_sampler_ctx_t *)device->context;
  memset(ctx, 0, sizeof(*ctx));
  ctx->handle = handle;
  ctx->sampler = sampler;
  ctx->interval_ms = interval_ms;
  ctx->duration_ms = duration_ms;
  _HID_LOCK();
  device->callbacks = _hid_sampler_callbacks;
  _HID_UNLOCK();
  return device;
}

#include "private.h"
#include <string.h>

// Once a sync succeeds: often enough to notice drift, not to hammer the server
#ifndef NET_NTP_HID_DEFAULT_POLLING_INTERVAL_MS
#define NET_NTP_HID_DEFAULT_POLLING_INTERVAL_MS (60u * 60u * 1000u)
#endif

// After one fails (no reply, no route yet): much sooner
#ifndef NET_NTP_HID_RETRY_INTERVAL_MS
#define NET_NTP_HID_RETRY_INTERVAL_MS (10u * 1000u)
#endif

///////////////////////////////////////////////////////////////////////////////
// CALLBACKS

// Its net_ntp_t, which hid_device_handle() also returns, is the first pointer
// of the device's context
static net_ntp_t *_net_ntp_hid_ntp(hid_device_t *device) {
  net_ntp_t *ntp = NULL;
  void *context = hid_device_context(device);
  if (context != NULL) {
    memcpy(&ntp, context, sizeof(ntp));
  }
  return ntp;
}

// On every hid_poll(), and never waits: a request's sent when one's due, and
// its reply's looked for on later polls. A failed one's retried soon, and a
// successful one waits the caller's interval.
static bool _net_ntp_hid_read(hid_device_t *device, void *userdata) {
  (void)userdata;
  net_ntp_t *ntp = _net_ntp_hid_ntp(device);
  if (ntp == NULL) {
    return false;
  }

  uint64_t now = sys_timestamp_ms();
  sys_date_t date;
  switch (net_ntp_response(ntp, &date)) {
  case net_ntp_status_pending:
    return false;
  case net_ntp_status_failed:
    ntp->next_ms = now + NET_NTP_HID_RETRY_INTERVAL_MS;
    sys_debugf("net", "ntp hid: failed, retrying in %ums",
               (unsigned)NET_NTP_HID_RETRY_INTERVAL_MS);
    return false;
  case net_ntp_status_done:
    ntp->next_ms = now + ntp->interval_ms;
    if (date.seconds == ntp->last_seconds) {
      return false;
    }
    ntp->last_seconds = date.seconds;
    return hid_event_queue_custom(device, net_ntp_event_time, &date,
                                  sizeof(date), NULL, NULL);
  case net_ntp_status_idle:
    break;
  }

  // Not waiting for a reply: send a request, if one's due
  if (now >= ntp->next_ms && !net_ntp_request(ntp)) {
    ntp->next_ms = now + NET_NTP_HID_RETRY_INTERVAL_MS;
  }
  return false;
}

// Doesn't own its net_ntp_t, whose net_ntp_deinit() is still the caller's
static bool _net_ntp_hid_deinit(hid_device_t *device, void *userdata) {
  (void)userdata;
  net_ntp_t *ntp = _net_ntp_hid_ntp(device);
  if (ntp != NULL && ntp->device == device) {
    ntp->device = NULL;
  }
  return true;
}

static const hid_device_callbacks_t _net_ntp_hid_callbacks = {
    .read = _net_ntp_hid_read,
    .deinit = _net_ntp_hid_deinit,
};

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

hid_device_t *net_ntp_register_hid(hid_t *instance, net_ntp_t *ntp,
                                   uint32_t polling_interval_ms,
                                   void *userdata) {
  if (ntp == NULL || !ntp->active || ntp->device != NULL) {
    return NULL;
  }

  // Polled every time, as it schedules itself
  hid_device_t *device = hid_register(instance, "ntp", 0, hid_type_other,
                                      hid_class_sensor, 0, userdata,
                                      _net_ntp_hid_callbacks);
  if (device == NULL) {
    return NULL;
  }
  memcpy(hid_device_context(device), &ntp, sizeof(ntp));
  ntp->device = device;
  ntp->last_seconds = 0;
  ntp->interval_ms = (polling_interval_ms != 0)
                         ? polling_interval_ms
                         : NET_NTP_HID_DEFAULT_POLLING_INTERVAL_MS;
  ntp->next_ms = 0; // due now
  return device;
}

bool net_ntp_event_date(const hid_event_t *event, sys_date_t *date) {
  if (event == NULL || event->type != hid_event_type_custom ||
      event->data.custom.kind != net_ntp_event_time ||
      event->data.custom.size != sizeof(sys_date_t) || !hid_event_current(event)) {
    return false;
  }
  // Its device is the NTP one, whichever backend another kind 1 is from
  hid_device_t *device = _net_ntp_device();
  if (device == NULL || device != event->device) {
    return false;
  }
  if (date != NULL) {
    memcpy(date, event->data.custom.value, sizeof(*date));
  }
  return true;
}

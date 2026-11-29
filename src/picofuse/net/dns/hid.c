#include "private.h"
#include <string.h>

_Static_assert(sizeof(net_dns_result_t) <= HID_EVENT_CUSTOM_SIZE,
               "a result fits a custom event's value");

///////////////////////////////////////////////////////////////////////////////
// CALLBACKS

static net_dns_t *_net_dns_hid_dns(hid_device_t *device) {
  net_dns_t *dns = NULL;
  void *context = hid_device_context(device);
  if (context != NULL) {
    memcpy(&dns, context, sizeof(dns));
  }
  return dns;
}

// On every hid_poll(), and never waits: lookups move on, and each which ends
// is queued as an event, while there's room for it
static bool _net_dns_hid_read(hid_device_t *device, void *userdata) {
  (void)userdata;
  net_dns_t *dns = _net_dns_hid_dns(device);
  if (dns == NULL) {
    return false;
  }
  _net_dns_lock();
  if (!dns->active) {
    _net_dns_unlock();
    return false;
  }
  _net_dns_poll(dns);
  bool queued = false;
  for (size_t i = 0; i < NET_DNS_MAX_LOOKUPS; i++) {
    _net_dns_lookup_t *lookup = &dns->lookups[i];
    if (lookup->id == 0 || lookup->quiet ||
        lookup->status == net_dns_status_pending) {
      continue;
    }
    if (!hid_event_queue_custom(device, net_dns_event_resolved, &lookup->result,
                                sizeof(lookup->result), NULL, NULL)) {
      break; // the next poll, when there's room
    }
    lookup->id = 0;
    queued = true;
  }
  _net_dns_unlock();
  return queued;
}

static bool _net_dns_hid_deinit(hid_device_t *device, void *userdata) {
  (void)userdata;
  net_dns_t *dns = _net_dns_hid_dns(device);
  _net_dns_lock();
  if (dns != NULL && dns->device == device) {
    dns->device = NULL;
  }
  _net_dns_unlock();
  return true;
}

static const hid_device_callbacks_t _net_dns_hid_callbacks = {
    .read = _net_dns_hid_read,
    .deinit = _net_dns_hid_deinit,
};

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

hid_device_t *net_dns_register_hid(hid_t *instance, net_dns_t *dns,
                                   void *userdata) {
  _net_dns_lock();
  bool available = dns != NULL && dns->active && dns->device == NULL;
  _net_dns_unlock();
  if (!available) {
    return NULL;
  }
  hid_device_t *device = hid_register(instance, "dns", 0, hid_type_other,
                                      hid_class_unknown, 0, userdata,
                                      _net_dns_hid_callbacks);
  if (device == NULL) {
    return NULL;
  }
  memcpy(hid_device_context(device), &dns, sizeof(dns));
  _net_dns_lock();
  dns->device = device;
  _net_dns_unlock();
  return device;
}

bool net_dns_event_result(const hid_event_t *event, net_dns_result_t *result) {
  if (event == NULL || event->type != hid_event_type_custom ||
      event->data.custom.kind != net_dns_event_resolved ||
      event->data.custom.size != sizeof(net_dns_result_t) ||
      !hid_event_current(event)) {
    return false;
  }
  hid_device_t *device = _net_dns_device();
  if (device == NULL || device != event->device) {
    return false;
  }
  if (result != NULL) {
    memcpy(result, event->data.custom.value, sizeof(*result));
  }
  return true;
}

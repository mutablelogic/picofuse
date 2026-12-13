#include "private.h"
#include <picofuse/sys.h>
#include <string.h>

///////////////////////////////////////////////////////////////////////////////
// GLOBALS

static hid_device_t *_net_device = NULL;

///////////////////////////////////////////////////////////////////////////////
// PRIVATE

hid_device_t *_net_hid_device(void) { return _net_device; }

// A connected or accepted stream goes with its event, and is closed with it
// unless it's taken
static void _net_stream_free(void *data) {
  if (data != NULL) {
    sys_iostream_close((sys_iostream_t *)data);
  }
}

bool _net_hid_queue_connection(hid_device_t *device, uint32_t id,
                               sys_iostream_t *stream) {
  net_connection_t connection = {.id = id, .connected = stream != NULL};
  return hid_event_queue_custom(device, net_event_connected, &connection,
                                sizeof(connection), stream,
                                stream != NULL ? _net_stream_free : NULL);
}

bool _net_hid_queue_accept(hid_device_t *device, net_listener_t *listener,
                           void *userdata, sys_iostream_t *stream,
                           const net_addr_t *remote, uint16_t remote_port) {
  net_accept_t accept = {.listener = listener,
                         .userdata = userdata,
                         .remote = *remote,
                         .remote_port = remote_port};
  return hid_event_queue_custom(device, net_event_accepted, &accept,
                                sizeof(accept), stream, _net_stream_free);
}

///////////////////////////////////////////////////////////////////////////////
// CALLBACKS

// On every hid_poll(), and never waits
static bool _net_hid_read(hid_device_t *device, void *userdata) {
  (void)userdata;
  bool queued = false;
  _net_sync_shared_lock();
  if (device == _net_device) {
    queued |= _net_connect_poll(device);
    queued |= _net_listener_poll(device);
  }
  _net_sync_shared_unlock();
  return queued;
}

static bool _net_hid_deinit(hid_device_t *device, void *userdata) {
  (void)userdata;
  _net_sync_shared_lock();
  if (_net_device == device) {
    _net_device = NULL;
    _net_connect_cancel_all();
  }
  _net_sync_shared_unlock();
  return true;
}

static const hid_device_callbacks_t _net_hid_callbacks = {
    .read = _net_hid_read,
    .deinit = _net_hid_deinit,
};

// The event's, if it's a custom one of that kind from the device
static const hid_custom_t *_net_hid_event(const hid_event_t *event,
                                          net_event_t kind) {
  if (event == NULL || event->type != hid_event_type_custom ||
      event->data.custom.kind != (uint32_t)kind) {
    return NULL;
  }
  _net_sync_shared_lock();
  bool ours = event->device != NULL && event->device == _net_device;
  _net_sync_shared_unlock();
  return ours && hid_event_current(event) ? &event->data.custom : NULL;
}

///////////////////////////////////////////////////////////////////////////////
// PUBLIC METHODS

hid_device_t *net_register_hid(hid_t *instance, void *userdata) {
  hid_device_t *device = NULL;
  _net_sync_shared_lock();
  if (_net_device == NULL) {
    device = hid_register(instance, "net", 0, hid_type_other, hid_class_unknown,
                          0, userdata, _net_hid_callbacks);
    _net_device = device;
  }
  _net_sync_shared_unlock();
  return device;
}

bool net_event_connection(const hid_event_t *event,
                          net_connection_t *connection) {
  const hid_custom_t *custom = _net_hid_event(event, net_event_connected);
  if (custom == NULL) {
    return false;
  }
  if (connection != NULL) {
    memcpy(connection, custom->value, sizeof(*connection));
  }
  return true;
}

bool net_event_accept(const hid_event_t *event, net_accept_t *accept) {
  const hid_custom_t *custom = _net_hid_event(event, net_event_accepted);
  if (custom == NULL) {
    return false;
  }
  if (accept != NULL) {
    memcpy(accept, custom->value, sizeof(*accept));
  }
  return true;
}

sys_iostream_t *net_event_take_stream(hid_event_t *event) {
  if (_net_hid_event(event, net_event_connected) == NULL &&
      _net_hid_event(event, net_event_accepted) == NULL) {
    return NULL;
  }
  sys_iostream_t *stream = (sys_iostream_t *)event->data.custom.data;
  event->data.custom.data = NULL;
  return stream;
}

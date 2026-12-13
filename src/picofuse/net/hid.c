#include "private.h"
#include <picofuse/sys.h>
#include <string.h>

///////////////////////////////////////////////////////////////////////////////
// TYPES

// A watched stream. Its pending flag's set by the stream's readiness callback,
// which may be on another thread, or in lwIP's interrupt context on a Pico,
// so it's only ever an atomic: a poll clears it, and queues an event.
typedef struct {
  sys_iostream_t *stream; // NULL if it's free, under the watch lock
  sys_atomic_t pending;
} _net_watch_t;

// What a net_event_readable event carries
typedef struct {
  sys_iostream_t *stream;
} _net_readable_t;

///////////////////////////////////////////////////////////////////////////////
// GLOBALS

static hid_device_t *_net_device = NULL;
static _net_watch_t _net_watches[NET_WATCH_CAPACITY];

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
                           sys_iostream_t *stream, const net_addr_t *remote,
                           uint16_t remote_port) {
  net_accept_t accept = {
      .listener = listener, .remote = *remote, .remote_port = remote_port};
  return hid_event_queue_custom(device, net_event_accepted, &accept,
                                sizeof(accept), stream, _net_stream_free);
}

// Something arrived, or it ended: only the flag, as this can be in interrupt
// context
static void _net_watch_callback(sys_iostream_t *stream, sys_iostream_mode_t events,
                                void *userdata) {
  (void)stream;
  (void)events;
  sys_atomic_set(&((_net_watch_t *)userdata)->pending, 1);
}

void _net_watch_closed(sys_iostream_t *stream) {
  _net_watch_lock();
  for (size_t i = 0; i < NET_WATCH_CAPACITY; i++) {
    if (_net_watches[i].stream == stream) {
      _net_watches[i].stream = NULL;
    }
  }
  _net_watch_unlock();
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
    _net_watch_lock();
    for (size_t i = 0; i < NET_WATCH_CAPACITY; i++) {
      _net_watch_t *watch = &_net_watches[i];
      if (watch->stream == NULL || sys_atomic_get(&watch->pending) == 0) {
        continue;
      }
      // Cleared first, so what arrives while it's queued is another event
      sys_atomic_set(&watch->pending, 0);
      _net_readable_t readable = {.stream = watch->stream};
      if (!hid_event_queue_custom(device, net_event_readable, &readable,
                                  sizeof(readable), NULL, NULL)) {
        sys_atomic_set(&watch->pending, 1);
        break; // the next poll, when there's room
      }
      queued = true;
    }
    _net_watch_unlock();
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

bool net_watch(sys_iostream_t *stream) {
  if (stream == NULL) {
    return false;
  }
  _net_watch_t *watch = NULL;
  _net_watch_lock();
  for (size_t i = 0; i < NET_WATCH_CAPACITY && watch == NULL; i++) {
    if (_net_watches[i].stream == stream) {
      _net_watch_unlock();
      return true; // already
    }
  }
  for (size_t i = 0; i < NET_WATCH_CAPACITY && watch == NULL; i++) {
    if (_net_watches[i].stream == NULL) {
      watch = &_net_watches[i];
      watch->stream = stream;
      // What arrived before it was watched
      sys_atomic_set(&watch->pending, 1);
    }
  }
  _net_watch_unlock();
  if (watch == NULL) {
    return false;
  }
  if (!sys_iostream_set_callback(stream, _net_watch_callback, watch)) {
    _net_watch_closed(stream);
    return false;
  }
  return true;
}

void net_unwatch(sys_iostream_t *stream) {
  if (stream == NULL) {
    return;
  }
  bool watched = false;
  _net_watch_lock();
  for (size_t i = 0; i < NET_WATCH_CAPACITY; i++) {
    watched |= _net_watches[i].stream == stream;
  }
  _net_watch_unlock();
  if (watched) {
    sys_iostream_set_callback(stream, NULL, NULL);
    _net_watch_closed(stream);
  }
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

sys_iostream_t *net_event_ready(const hid_event_t *event) {
  const hid_custom_t *custom = _net_hid_event(event, net_event_readable);
  if (custom == NULL) {
    return NULL;
  }
  _net_readable_t readable;
  memcpy(&readable, custom->value, sizeof(readable));
  return readable.stream;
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

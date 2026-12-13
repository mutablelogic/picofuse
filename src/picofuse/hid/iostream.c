#include "private.h"
#include <picofuse/hid.h>
#include <stddef.h>
#include <string.h>

///////////////////////////////////////////////////////////////////////////////
// TYPES

// The device's context: the stream first, as hid_device_handle() returns it,
// then the readiness its callback's seen since a poll last queued an event
typedef struct {
  sys_iostream_t *stream;
  sys_atomic_t pending; // sys_iostream_mode_t bits
} _hid_iostream_ctx_t;

_Static_assert(sizeof(_hid_iostream_ctx_t) <= HID_DEVICE_CONTEXT_SIZE,
               "the context fits the device's");

///////////////////////////////////////////////////////////////////////////////
// CALLBACKS

// The stream's readiness callback, which may be on its own thread, or in
// interrupt context, as lwIP's are on a Pico: so it only notes what's ready,
// and a poll queues the event
static void _hid_iostream_callback(sys_iostream_t *stream,
                                   sys_iostream_mode_t events,
                                   void *userdata) {
  (void)stream;
  _hid_iostream_ctx_t *ctx = (_hid_iostream_ctx_t *)userdata;
  sys_atomic_set_bits(&ctx->pending, (uint32_t)events);
}

// On every hid_poll(): one event for whatever's ready since the last, which is
// kept for the next poll if there's no room, so none is lost
static bool _hid_iostream_read(hid_device_t *device, void *userdata) {
  (void)userdata;
  _hid_iostream_ctx_t *ctx = (_hid_iostream_ctx_t *)hid_device_context(device);
  if (ctx == NULL) {
    return false;
  }
  uint32_t events = sys_atomic_get(&ctx->pending);
  while (events != 0 && !sys_atomic_compare_swap(&ctx->pending, &events, 0)) {
  }
  if (events == 0) {
    return false;
  }
  if (!hid_event_queue_iostream(device, (sys_iostream_mode_t)events)) {
    sys_atomic_set_bits(&ctx->pending, events);
    return false;
  }
  return true;
}

static bool _hid_iostream_device_deinit(hid_device_t *device,
                                        void *userdata) {
  (void)userdata; // the caller's own data now - see hid_device_userdata()

  sys_iostream_t *stream;
  memcpy(&stream, device->context, sizeof(stream));

  // HID doesn't own this stream - only detach, never sys_iostream_close()
  // it. See hid_register_iostream()'s own doc.
  sys_iostream_set_callback(stream, NULL, NULL);
  return true;
}

static const hid_device_callbacks_t _hid_iostream_callbacks = {
    .read = _hid_iostream_read,
    .deinit = _hid_iostream_device_deinit,
};

///////////////////////////////////////////////////////////////////////////////
// METHODS

hid_device_t *hid_register_iostream(hid_t *instance, sys_iostream_t *stream,
                                    void *userdata) {
  if (stream == NULL) {
    return NULL;
  }

  // Readable to start with, so what arrived before it's registered isn't
  // missed: the first poll queues an event for it
  _hid_iostream_ctx_t ctx = {.stream = stream};
  sys_atomic_init(&ctx.pending, (uint32_t)sys_iostream_event_read);
  hid_device_t *device =
      hid_register_context(instance, "iostream", 0, hid_type_iostream, hid_class_unknown,
                           0, userdata, &ctx, sizeof(ctx), _hid_iostream_callbacks);
  if (device == NULL) {
    return NULL;
  }

  // Replaces any callback already attached to stream - see this
  // function's own doc on why that's the caller's problem to avoid, not
  // something this can detect (sys_iostream_t has no "current callback"
  // getter).
  if (!sys_iostream_set_callback(stream, _hid_iostream_callback,
                                 hid_device_context(device))) {
    hid_deregister(instance, device);
    return NULL;
  }

  return device;
}

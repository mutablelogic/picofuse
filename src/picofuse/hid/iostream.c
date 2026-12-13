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
// and a poll queues the event. A stream's thread can call it after the device's
// deregistered, as detaching doesn't wait for it, and its slot can be another
// device's by then: so it's checked under HID's lock, which is safe in
// interrupt context, that it's still this stream's.
static void _hid_iostream_callback(sys_iostream_t *stream,
                                   sys_iostream_mode_t events,
                                   void *userdata) {
  hid_device_t *device = (hid_device_t *)userdata;
  _hid_iostream_ctx_t *ctx = (_hid_iostream_ctx_t *)device->context;
  _HID_LOCK();
  if (device->type == hid_type_iostream && ctx->stream == stream) {
    sys_atomic_set_bits(&ctx->pending, (uint32_t)events);
  }
  _HID_UNLOCK();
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

  _hid_iostream_ctx_t ctx = {.stream = stream};
  sys_atomic_init(&ctx.pending, 0);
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
  if (!sys_iostream_set_callback(stream, _hid_iostream_callback, device)) {
    hid_deregister(instance, device);
    return NULL;
  }

  // Readable once it's attached, so what arrived before isn't missed: the next
  // poll queues an event for it, and anything after is the callback's
  _hid_iostream_ctx_t *attached = (_hid_iostream_ctx_t *)hid_device_context(device);
  if (attached != NULL) {
    sys_atomic_set_bits(&attached->pending, (uint32_t)sys_iostream_event_read);
  }
  return device;
}

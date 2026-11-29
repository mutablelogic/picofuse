#include "private.h"
#include <picofuse/hid.h>
#include <picofuse/sys.h>
#include <stddef.h>
#include <string.h>

// Lock keys (CapsLock/NumLock/ScrollLock) toggle their bit on each press
// rather than tracking held/released like other modifiers; see their
// handling in hid_event_queue_keycode(). Kept private rather than a public
// hid_state_t mask, since unlike e.g. hid_state_shift (left vs. right sides
// of the *same* modifier), the three lock keys are unrelated toggles, so
// "is any lock active" isn't a meaningful query to expose.
#define _HID_STATE_LOCK_MASK                                                   \
  (hid_state_caps_lock | hid_state_num_lock | hid_state_scroll_lock)

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

// Retain a free event slot from the pool for a device, pre-tagged with its
// payload type so a claimed-but-not-yet-filled slot can never be mistaken for
// a free one, and with the device and its registration's generation, taken
// together under the lock, so an event filled for one registration can't be
// taken for the next's if the device's replaced before it's pushed.
hid_event_t *_hid_event_retain(hid_device_t *device, hid_event_type_t type) {
  if (device == NULL || type == hid_event_type_none) {
    return NULL;
  }

  _HID_LOCK();
  hid_t *instance = device->instance;
  for (size_t i = 0; instance != NULL && i < HID_EVENT_CAPACITY; i++) {
    hid_event_t *event = &instance->events[i];
    if (event->type == hid_event_type_none) {
      *event = (hid_event_t){0};
      event->type = type;
      event->device = device;
      event->generation = device->generation;
      _HID_UNLOCK();
      return event;
    }
  }
  _HID_UNLOCK();

  sys_debugf("hid", "event pool exhausted (capacity=%u)",
             (unsigned)HID_EVENT_CAPACITY);
  return NULL;
}

// Release a previously retained event slot back to the pool, and a custom
// event's data, which it frees outside the lock, as free may do anything.
// Bounds-checks
// against the singleton directly rather than via event->device->instance -
// hid_event_free()'s timer auto-deregister case below clears the device
// slot (including its ->instance field) before this runs, so going through
// event->device would read a stale/zeroed pointer here instead.
static void _hid_event_release(hid_event_t *event) {
  hid_t *instance = _hid_singleton();
  if (instance == NULL || event == NULL) {
    return;
  }

  ptrdiff_t slot = event - instance->events;
  if (slot < 0 || (size_t)slot >= HID_EVENT_CAPACITY) {
    return;
  }

  hid_custom_free_t release = NULL;
  void *data = NULL;
  _HID_LOCK();
  if (event->type == hid_event_type_custom) {
    release = event->data.custom.free;
    data = event->data.custom.data;
  }
  *event = (hid_event_t){0};
  _HID_UNLOCK();
  if (release != NULL) {
    release(data);
  }
}

///////////////////////////////////////////////////////////////////////////////
// METHODS

// Push a retained-and-filled event onto its owning instance's queue,
// releasing it back to the pool if the push itself fails for any reason
// (queue full, or the owning device having been concurrently deregistered
// between _hid_event_retain() and here - see _hid_event_release()'s own
// note on why that leaves event->device->instance stale rather than
// simply NULL).
bool _hid_event_push(hid_event_t *event) {
  if (event == NULL) {
    return false;
  }

  if (event->device == NULL || event->device->instance == NULL) {
    _hid_event_release(event);
    return false;
  }

  if (!sys_event_queue_try_push(event->device->instance->queue,
                                (sys_event_t)event)) {
    hid_event_free(event);
    return false;
  }
  return true;
}

bool hid_event_queue_keycode(hid_device_t *device, hid_state_t state,
                             uint16_t keycode) {
  if (device == NULL) {
    return false;
  }

  hid_event_t *event =
      _hid_event_retain(device, hid_event_type_keycode);
  if (event == NULL) {
    return false;
  }

  // Modifier/lock keys fold into the device's persisted state rather than
  // just being reported per-event, so a later unrelated keycode still
  // reflects e.g. Shift being held. Lock keys are the exception: they
  // toggle once per press rather than tracking held/released.
  //
  // The read-modify-write of device->state/device->keycode is locked -
  // this can run from GPIO edge-interrupt context (see
  // _hid_gpio_callback()'s own doc), and on a two-core Pico both cores can
  // service edge interrupts for the same device concurrently, racing on
  // these fields with no lock otherwise.
  hid_state_t translated_state = hid_keycode_to_state(keycode);
  hid_state_t next_state;

  _HID_LOCK();
  next_state = device->state;

  if ((state & hid_state_on) != 0) {
    if ((translated_state & _HID_STATE_LOCK_MASK) != 0) {
      next_state ^= translated_state;
    } else if (translated_state != hid_state_none) {
      next_state |= translated_state;
    }
    next_state |= hid_state_on;
    next_state &= ~(hid_state_t)hid_state_off;
  }

  if ((state & hid_state_off) != 0) {
    // Lock keys are left untouched on release - the toggle already
    // happened on press, and clearing here would immediately undo it.
    if (translated_state != hid_state_none &&
        (translated_state & _HID_STATE_LOCK_MASK) == 0) {
      next_state &= ~translated_state;
    }
    next_state |= hid_state_off;
    next_state &= ~(hid_state_t)hid_state_on;
  }

  device->state = next_state;
  device->keycode = keycode;
  _HID_UNLOCK();

  // Transient one-shot annotations (auto-repeat, click counts) describe
  // this event only, so they're reported here without being folded into
  // device->state, where they'd otherwise incorrectly linger and show up
  // on unrelated later events.
  hid_state_t transient_state =
      state & (hid_state_repeat | hid_state_click | hid_state_double_click |
               hid_state_triple_click | hid_state_long_click);

  event->device = device;
  event->data.keycode.state = next_state | transient_state;
  event->data.keycode.keycode = keycode;
  return _hid_event_push(event);
}

bool hid_event_queue_metric_float(hid_device_t *device, const char *name,
                                  const char *unit, float value) {
  if (device == NULL || name == NULL || unit == NULL) {
    return false;
  }

  hid_event_t *event =
      _hid_event_retain(device, hid_event_type_metric);
  if (event == NULL) {
    return false;
  }

  event->device = device;
  event->data.metric.name = name;
  event->data.metric.unit = unit;
  event->data.metric.value = value;
  _HID_LOCK();
  event->data.metric.userdata = device->userdata;
  _HID_UNLOCK();
  return _hid_event_push(event);
}

bool hid_event_queue_touch(hid_device_t *device, hid_state_t state,
                          pix_point_t point, uint8_t slot, uint8_t pressure) {
  if (device == NULL) {
    return false;
  }

  hid_event_t *event = _hid_event_retain(device, hid_event_type_touch);
  if (event == NULL) {
    return false;
  }

  event->device = device;
  event->data.touch.state = state;
  event->data.touch.point = point;
  event->data.touch.slot = slot;
  event->data.touch.pressure = pressure;
  return _hid_event_push(event);
}

bool hid_event_queue_signal(hid_device_t *device, sys_env_signal_t signal) {
  if (device == NULL || signal == sys_env_signal_none) {
    return false;
  }

  hid_event_t *event =
      _hid_event_retain(device, hid_event_type_signal);
  if (event == NULL) {
    return false;
  }

  event->device = device;
  event->data.signal.signal = signal;
  return _hid_event_push(event);
}

bool hid_event_queue_wifi(hid_device_t *device, hw_wifi_event_t event_type,
                          const hw_wifi_network_t *network) {
  if (device == NULL) {
    return false;
  }

  hid_event_t *event = _hid_event_retain(device, hid_event_type_wifi);
  if (event == NULL) {
    return false;
  }

  // Copied by value rather than stored as a pointer
  event->device = device;
  event->data.wifi.event = event_type;
  if (network != NULL) {
    event->data.wifi.network = *network;
    event->data.wifi.has_network = true;
  } else {
    event->data.wifi.has_network = false;
  }
  return _hid_event_push(event);
}

bool hid_event_queue_usb(hid_device_t *device, hw_usb_event_t event_type,
                         const hw_usb_device_t *usb_device) {
  if (device == NULL) {
    return false;
  }

  hid_event_t *event = _hid_event_retain(device, hid_event_type_usb);
  if (event == NULL) {
    return false;
  }

  // Copied by value rather than stored as a pointer
  event->device = device;
  event->data.usb.event = event_type;
  if (usb_device != NULL) {
    event->data.usb.device = *usb_device;
    event->data.usb.has_device = true;
  } else {
    event->data.usb.has_device = false;
  }
  return _hid_event_push(event);
}

bool hid_event_queue_iostream(hid_device_t *device,
                              sys_iostream_event_t events) {
  if (device == NULL || events == sys_iostream_event_none) {
    return false;
  }

  hid_event_t *event =
      _hid_event_retain(device, hid_event_type_iostream);
  if (event == NULL) {
    return false;
  }

  event->device = device;
  event->data.iostream.events = events;
  _HID_LOCK();
  event->data.iostream.userdata = device->userdata;
  _HID_UNLOCK();
  return _hid_event_push(event);
}

bool hid_event_queue_time(hid_device_t *device, const sys_date_t *date) {
  if (device == NULL || date == NULL) {
    return false;
  }

  hid_event_t *event = _hid_event_retain(device, hid_event_type_time);
  if (event == NULL) {
    return false;
  }

  event->device = device;
  event->data.time.date = *date;
  return _hid_event_push(event);
}

// data is the event's from here: freed with it, or now, if it can't be queued
bool hid_event_queue_custom(hid_device_t *device, uint32_t kind,
                            const void *value, size_t size, void *data,
                            hid_custom_free_t release) {
  hid_event_t *event = NULL;
  if (device != NULL && size <= HID_EVENT_CUSTOM_SIZE &&
      (value != NULL || size == 0)) {
    event = _hid_event_retain(device, hid_event_type_custom);
  }
  if (event == NULL) {
    if (release != NULL) {
      release(data);
    }
    return false;
  }

  event->device = device;
  event->data.custom.kind = kind;
  event->data.custom.data = data;
  event->data.custom.free = release;
  event->data.custom.size = size;
  if (size > 0) {
    memcpy(event->data.custom.value, value, size);
  }
  _HID_LOCK();
  event->data.custom.userdata = device->userdata;
  _HID_UNLOCK();
  return _hid_event_push(event);
}

bool hid_event_current(const hid_event_t *event) {
  if (event == NULL || event->device == NULL) {
    return false;
  }
  _HID_LOCK();
  bool current = event->device->type != hid_type_none &&
                 event->device->generation == event->generation;
  _HID_UNLOCK();
  return current;
}

bool hid_event_owned(const hid_t *instance, sys_event_t event) {
  if (instance == NULL || event == NULL) {
    return false;
  }

  // Compare addresses as integers, as they may not point into the same object
  uintptr_t start = (uintptr_t)instance->events;
  uintptr_t at = (uintptr_t)event;
  if (at < start || at - start >= sizeof(instance->events) ||
      (at - start) % sizeof(hid_event_t) != 0) {
    return false;
  }
  return ((const hid_event_t *)event)->type != hid_event_type_none;
}

void hid_event_free(hid_event_t *event) {
  // A one-shot timer's sys_timer_t is already gone by the time its event
  // reaches here (see timer.c's _hid_timer_callback) - this is what
  // finally releases the hid_device_t pool slot back, deferred until the
  // consumer is done with the event (event->device must stay valid until
  // then).
  //
  // Only an event of the registration which is still there: a stale one's
  // slot may be another one-shot timer's now, whose own event releases it.
  hid_t *instance = NULL;
  hid_device_t *device = NULL;
  if (event != NULL && event->type == hid_event_type_timer && event->device != NULL) {
    _HID_LOCK();
    if (event->device->type != hid_type_none &&
        event->device->generation == event->generation) {
      // A repeating timer's next tick can be queued now this one's handled
      event->device->timer_pending = false;
      if (event->device->timer_remove_after_event) {
        device = event->device;
        instance = device->instance;
        device->timer_remove_after_event = false;
      }
    }
    _HID_UNLOCK();
  }
  if (instance != NULL) {
    hid_deregister(instance, device);
  }

  _hid_event_release(event);
}

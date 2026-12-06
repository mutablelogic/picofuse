#pragma once
#include <picofuse/hid.h>
#include <picofuse/hw.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief Internal representation of a HID device. */
struct hid_device_t {
  // Device information
  hid_t *instance;
  const char *name;
  uint32_t id;
  uint32_t generation; // this registration's, which its events carry, as a
                       // slot's reused - see hid_event_current()
  hid_class_t hid_class;
  hid_device_callbacks_t callbacks;

  // Device state
  uint16_t keycode;
  hid_state_t state;
  hid_type_t type;

  // Polling/timer state
  uint32_t polling_interval_ms;
  uint64_t last_event_ms;
  bool reading; // a worker's in its read callback, so the others skip it
  bool timer_repeating;
  bool timer_remove_after_event;
  // A repeating timer's event is in the queue, or being handled, so its next
  // tick is skipped - see timer.c's _hid_timer_callback()
  bool timer_pending;

  // GPIO state - see hid_register_gpio() in gpio.c. When true, a falling
  // edge reports hid_state_on and a rising edge hid_state_off (for a
  // pull-up-wired, active-low input).
  bool gpio_invert;
  // Edges closer than this to the last are ignored, or none are if 0 - see
  // hid_gpio_config_t
  uint16_t gpio_debounce_ms;
  // A held button repeats every gpio_repeat_interval_ms, or never if 0, from
  // gpio_repeat_delay_ms after it's pressed
  uint16_t gpio_repeat_delay_ms;
  uint16_t gpio_repeat_interval_ms;
  // An edge was seen, so the pin's read once its bouncing's over, in case the
  // last edge was one which was ignored - see gpio.c's _hid_gpio_device_read()
  bool gpio_settling;
  uint64_t gpio_edge_ms;   // when the last edge was accepted
  uint64_t gpio_repeat_ms; // when a held button next repeats

  // The caller's own opaque pointer, from whichever hid_register*()
  // function's `userdata` parameter created this device - always this and
  // nothing else, returned verbatim by hid_device_userdata(). A backend's
  // own hardware/system handle (hw_gpio_t*, hw_wifi_t*, sys_timer_t*, ...)
  // never lives here - see context below.
  void *userdata;

  // Scratch space for a backend's own private per-device state - see
  // HID_DEVICE_CONTEXT_SIZE and hid_device_handle(). Unused by
  // hid_type_signal and generic hid_register() devices (nothing to store,
  // so this stays zeroed - hid_device_handle() reports NULL for them).
  // gpio.c/wifi.c/timer.c each store their single hw_gpio_t*/hw_wifi_t*/
  // sys_timer_t* handle as the first pointer-sized slot here; adc.c
  // overlays a larger struct (handles plus a last-seen reading for
  // change-detection) whose own first field is deliberately its
  // hw_adc_t*, for the same reason.
  _Alignas(max_align_t) uint8_t context[HID_DEVICE_CONTEXT_SIZE];
};

/** @brief Internal representation of a HID instance. */
struct hid_t {
  sys_event_queue_t *queue;
  uint32_t generations; // the last registration's generation, from 1
  hid_event_t events[HID_EVENT_CAPACITY];
  hid_device_t devices[HID_DEVICE_CAPACITY];
};

///////////////////////////////////////////////////////////////////////////////
// SHARED INTERNAL HELPERS

// The lock for the device and event pools, which interrupts (on a Pico) and timer
// threads (on a host) use at the same time as the run loop's workers. It isn't
// recursive, and backend callbacks never run while it's held.
void _hid_lock(void);
void _hid_unlock(void);
#define _HID_LOCK() _hid_lock()
#define _HID_UNLOCK() _hid_unlock()
//
// hid.c/event.c/timer.c/... are all part of the same module and share
// these across translation units via this header, the same way
// hw/led/led.h shares _hw_led_alloc()/_hw_led_context() across
// led_gpio.c/led_pwm.c/etc.

// Defined in hid.c. Gives other hid/*.c files access to the singleton
// instance without exposing it as a global - e.g. to scan
// instance->devices[] for the device a raw backend handle belongs to.
// Returns NULL when not (yet) initialized.
hid_t *_hid_singleton(void);

// Defined in event.c. Retain a free event slot from the device's instance's events,
// pre-tagged with its payload type, the device, and its registration's generation
// (see hid_event_current()) - the caller fills in the rest of the
// payload and pushes it with _hid_event_push().
hid_event_t *_hid_event_retain(hid_device_t *device, hid_event_type_t type);

// Defined in event.c. Push a retained-and-filled event onto its owning
// instance's queue, releasing it back to the pool on failure (mirrors the
// push-or-free pattern every hid_event_queue_*() helper needs).
bool _hid_event_push(hid_event_t *event);

// Defined in gpio.c. Wraps an already-initialized gpio handle as a HID
// device; `invert` controls whether a rising or falling edge reports
// hid_state_on (see hid_device_t.gpio_invert), and the config, which may be
// NULL, its debounce. `userdata` is the caller's own opaque pointer (see
// hid_device_t.userdata) - gpio itself is stored in the new device's context
// (see hid_device_t.context). Used by hid_register_gpio() and by
// userbutton.c's hid_register_user_button(), which gets its handle from
// hw_gpio_init_userbutton() instead of calling hw_gpio_init() itself.
hid_device_t *_hid_register_gpio(hid_t *instance, hw_gpio_t *gpio,
                                 uint16_t keycode, bool invert,
                                 const hid_gpio_config_t *config, void *userdata);

// Defined in sampler.c. A sensor which HID samples on an interval: start()
// starts a measurement, which takes the duration it's registered with, or is
// NULL for a sensor which is always measuring, and fetch() queues a sample's
// events (with hid_event_queue_metric_float() and the like) once it's done.
// A poll never waits for the sensor: a measurement is started on one poll and
// fetched on a later one, and each poll sets when the next is.
typedef enum {
  _hid_sample_pending, // not done yet
  _hid_sample_failed,  // or nothing was queued
  _hid_sample_queued,  // an event at least was queued
} _hid_sample_t;

typedef struct {
  bool (*start)(void *handle);
  _hid_sample_t (*fetch)(void *handle, hid_device_t *device);
} _hid_sampler_t;

// Defined in sampler.c. Registers a sensor, of class hid_class_sensor, whose
// handle is hid_device_handle()'s. interval_ms is between the starts of
// samples, 0 for HID_SAMPLER_INTERVAL_MS, and at least duration_ms and a
// margin. It's at most HID_SAMPLER_INTERVAL_MAX_MS, about 24 days, as the
// sampler's times are 32 bits, which must not wrap between polls.
#define HID_SAMPLER_INTERVAL_MS 5000u
#define HID_SAMPLER_INTERVAL_MAX_MS 0x7FFFFFFFu
#define HID_SAMPLER_MARGIN_MS 50u
hid_device_t *_hid_register_sampler(hid_t *instance, const char *name,
                                    void *handle, const _hid_sampler_t *sampler,
                                    uint32_t interval_ms, uint32_t duration_ms,
                                    void *userdata);

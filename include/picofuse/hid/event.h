/**
 * @file event.h
 * @brief HID event type definitions.
 * @defgroup HIDEvents Events
 * @ingroup HID
 * @brief HID event types/payloads, the keycode/state definitions they
 * carry (see keycode.h), and the hid_event_queue_*()/hid_event_free()
 * functions that produce and release them.
 * @details
 * Events are received from the `sys_event_queue_t*` that was passed to
 * `hid_init()` when the HID instance was created - pop from it with
 * `sys_event_queue_pop()`/`_try_pop()`/`_timed_pop()` and cast the
 * returned `sys_event_t` back to a `hid_event_t*`. `hid_poll()` and the
 * various backends (gpio/timer/signal/wifi/...) are what push events onto
 * that queue in the first place, via the `hid_event_queue_*()` functions
 * below.
 *
 * Every popped event is owned by whichever consumer popped it, and comes
 * from a fixed-size internal pool (see `HID_EVENT_CAPACITY`), not the heap
 * - so it must be released with `hid_event_free()` once handled, or that
 * pool slot is leaked for the remaining lifetime of the HID instance. For
 * a one-shot `hid_register_timer()` device specifically, freeing its
 * event is also what finally deregisters the device - see
 * `hid_event_free()`'s own doc.
 */
#pragma once
#include "device.h"
#include "keycode.h"
#include <picofuse/hw/usb.h>
#include <picofuse/hw/wifi.h>
#include <picofuse/pix/types.h>
#include <picofuse/sys/date.h>
#include <picofuse/sys/io.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/**
 * @brief Maximum number of in-flight HID events tracked by one HID
 * instance.
 * @ingroup HIDEvents
 *
 * An event occupies a pool slot from the point it's queued (by a
 * hid_event_queue_*() helper) until the consumer releases it with
 * hid_event_free(). Override at compile time, for example:
 * `-DHID_EVENT_CAPACITY=64`.
 */
#ifndef HID_EVENT_CAPACITY
#define HID_EVENT_CAPACITY 16u
#endif

/**
 * @brief Bytes of value a custom event carries in place, without allocating.
 * @ingroup HIDEvents
 *
 * Larger payloads go in its data, which it frees - see hid_custom_t.
 * Override at compile time, for example: `-DHID_EVENT_CUSTOM_SIZE=96`.
 */
#ifndef HID_EVENT_CUSTOM_SIZE
#define HID_EVENT_CUSTOM_SIZE 64u
#endif

/**
 * @brief HID event payload selector.
 * @ingroup HIDEvents
 */
typedef enum {
  hid_event_type_none = 0,
  hid_event_type_keycode = 1,
  hid_event_type_touch = 2,
  hid_event_type_metric = 3,
  hid_event_type_timer = 4,
  hid_event_type_signal = 5,
  hid_event_type_wifi = 6,
  hid_event_type_iostream = 7,
  hid_event_type_time = 8,
  hid_event_type_usb = 9,
  hid_event_type_custom = 10,
} hid_event_type_t;

/**
 * @brief Keycode-oriented HID event payload.
 * @ingroup HIDEvents
 */
typedef struct {
  hid_state_t state; ///< HID state flags for this event.
  uint16_t keycode;  ///< HID keycode associated with the event.
} hid_keycode_t;

/**
 * @brief Touch-oriented HID event payload.
 * @ingroup HIDEvents
 */
typedef struct {
  hid_state_t state; ///< HID state flags for this touch event.
  pix_point_t point; ///< Touch/event coordinates in pixels.
  uint8_t slot;      ///< Touch slot index for multi-touch tracking.
  uint8_t pressure;  ///< Raw pressure reading, where the controller
                     ///< supports one (e.g. a resistive touch panel) - 0
                     ///< for controllers with no pressure sensing (e.g. a
                     ///< capacitive one), not a meaningful "no touch"
                     ///< value in its own right.
} hid_touch_t;

/**
 * @brief Metric-oriented HID event payload.
 * @ingroup HIDEvents
 */
typedef struct {
  const char *name; ///< Metric name.
  const char *unit; ///< Metric unit string.
  float value;      ///< Metric value.
  void *userdata;   ///< The device's userdata when the event was queued, so an event
                    ///< from a device which has since been deregistered, and whose
                    ///< slot has been registered again, can be told apart.
} hid_metric_t;

/**
 * @brief Timer-oriented HID event payload.
 * @ingroup HIDEvents
 */
typedef struct {
  void *userdata; ///< Timer userdata associated with this event.
} hid_timer_t;

/**
 * @brief Signal-oriented HID event payload.
 * @ingroup HIDEvents
 */
typedef struct {
  sys_env_signal_t signal; ///< Environment signal captured by HID source.
} hid_signal_t;

/**
 * @brief Wi-Fi-oriented HID event payload.
 * @ingroup HIDEvents
 *
 * @p network is copied by value into this event at the point it's queued -
 * unlike hw_wifi_callback_t's own @p network parameter (which some
 * backends pass as a pointer to worker-thread-local storage, valid only
 * for the duration of that callback), this is safe to read at any point up
 * until hid_event_free(). @p has_network is false for events with no
 * associated network (a plain disconnect, or the scan-complete marker), in
 * which case @p network itself is unspecified.
 */
typedef struct {
  hw_wifi_event_t event;     ///< Wi-Fi status event (see hw_wifi_event_t).
  hw_wifi_network_t network; ///< Associated network info - only valid if
                             ///< has_network is true.
  bool has_network;          ///< True if network is populated.
} hid_wifi_t;

/**
 * @brief USB-hotplug-oriented HID event payload.
 * @ingroup HIDEvents
 *
 * @p device is copied by value into this event at the point it's queued -
 * unlike hw_usb_callback_t's own @p device parameter (which some backends
 * pass as a pointer to worker-thread-local storage, valid only for the
 * duration of that callback), this is safe to read at any point up until
 * hid_event_free(). @p has_device is false for the enumeration-complete
 * marker (see hw_usb_init()'s own doc), in which case @p device itself is
 * unspecified.
 */
typedef struct {
  hw_usb_event_t event;   ///< USB hotplug event (see hw_usb_event_t).
  hw_usb_device_t device; ///< Associated device - only valid if has_device
                          ///< is true.
  bool has_device;        ///< True if device is populated.
} hid_usb_t;

/**
 * @brief Stream-readiness-oriented HID event payload.
 * @ingroup HIDEvents
 */
typedef struct {
  sys_iostream_event_t events; ///< Readiness event(s) that occurred - see
                               ///< sys_iostream_event_t; may combine
                               ///< sys_iostream_event_read and
                               ///< sys_iostream_event_write.
  void *userdata;              ///< The device's userdata when the event was
                               ///< queued, as for hid_metric_t.
} hid_iostream_t;

/**
 * @brief Time-oriented HID event payload.
 * @ingroup HIDEvents
 */
typedef struct {
  sys_date_t date; ///< Reported date/time (UTC - tzoffset is always 0).
} hid_time_t;

/**
 * @brief Frees a custom event's data, as the event's freed.
 * @ingroup HIDEvents
 */
typedef void (*hid_custom_free_t)(void *data);

/**
 * @brief A custom event's payload: one from a backend outside the HID module,
 * such as the net module's, registered with hid_register().
 * @ingroup HIDEvents
 *
 * Its kind is the backend's own, and means something for that backend's
 * devices only: a consumer tells backends apart by the event's device. A small
 * value is copied in place; anything larger, or which can't be copied, goes in
 * data, which free releases as the event's freed, or if it can't be queued.
 */
typedef struct {
  uint32_t kind;          ///< What happened, in the backend's own terms.
  void *userdata;         ///< The device's userdata when the event was queued.
  void *data;             ///< The backend's, or NULL; freed with the event.
  hid_custom_free_t free; ///< Frees data, or NULL if there's nothing to free.
  size_t size;            ///< The bytes of value used.
  uint8_t value[HID_EVENT_CUSTOM_SIZE]; ///< Copied in; copy out with memcpy().
} hid_custom_t;

/**
 * @brief Represents a single HID input event.
 * @ingroup HIDEvents
 */
typedef struct {
  hid_device_t *device;  ///< HID child-device associated with this event.
  uint32_t generation;   ///< The registration of @ref device it's from, as its
                         ///< slot can be reused - see hid_event_current().
  hid_event_type_t type; ///< Event payload tag.
  union {
    hid_keycode_t keycode;
    hid_touch_t touch;
    hid_metric_t metric;
    hid_timer_t timer;
    hid_signal_t signal;
    hid_wifi_t wifi;
    hid_iostream_t iostream;
    hid_time_t time;
    hid_usb_t usb;
    hid_custom_t custom;
  } data; ///< Payload selected by type.
} hid_event_t;

/**
 * @brief Queue a keycode-based HID event to the owning HID instance queue.
 * @ingroup HIDEvents
 * @param device HID device associated with the event.
 * @param state Input transition flags to apply (for example
 * hid_state_on/hid_state_off).
 * @param keycode HID keycode associated with the event.
 * @retval true Event queued successfully.
 * @retval false Queueing failed.
 *
 * The helper applies @p state to the device-local HID state, then queues an
 * event containing the resulting state snapshot.
 */
bool hid_event_queue_keycode(hid_device_t *device, hid_state_t state,
                             uint16_t keycode);

/**
 * @brief Queue a float metric HID event to a HID instance queue.
 * @ingroup HIDEvents
 * @param device HID device associated with the destination queue.
 * @param name Metric name string.
 * @param unit Metric unit string.
 * @param value Metric value.
 * @retval true Event queued successfully.
 * @retval false Queueing failed.
 */
bool hid_event_queue_metric_float(hid_device_t *device, const char *name,
                                  const char *unit, float value);

/**
 * @brief Queue a touch HID event to the owning HID instance queue.
 * @ingroup HIDEvents
 * @param device HID device associated with the event.
 * @param state Touch state flags for this event.
 * @param point Touch coordinates in pixels.
 * @param slot Touch slot index.
 * @param pressure Raw pressure reading, or 0 for a controller with no
 * pressure sensing - see @ref hid_touch_t::pressure's own doc.
 * @retval true Event queued successfully.
 * @retval false Queueing failed.
 *
 * There is no generic `hid_register_touch()` helper - unlike a GPIO
 * button or a timer, a touch controller is its own driver (@ref FT6236,
 * @ref STMPE610) with its own bus/register protocol, so each one calls
 * this directly from its own `_hid_*_register()`-equivalent (e.g. @ref
 * dev_ft6236_register_hid), the same way ADC/temperature drivers call
 * @ref hid_event_queue_metric_float directly rather than through a
 * shared helper.
 */
bool hid_event_queue_touch(hid_device_t *device, hid_state_t state,
                           pix_point_t point, uint8_t slot, uint8_t pressure);

/**
 * @brief Queue a signal HID event to the owning HID instance queue.
 * @ingroup HIDEvents
 * @param device HID device associated with the event.
 * @param signal Environment signal value to publish.
 * @retval true Event queued successfully.
 * @retval false Queueing failed.
 */
bool hid_event_queue_signal(hid_device_t *device, sys_env_signal_t signal);

/**
 * @brief Queue a Wi-Fi status HID event to the owning HID instance queue.
 * @ingroup HIDEvents
 * @param device HID device associated with the event.
 * @param event Wi-Fi status event to publish (see hw_wifi_event_t).
 * @param network Associated network info, or NULL if not applicable.
 * Copied by value into the queued event - see hid_wifi_t.
 * @retval true Event queued successfully.
 * @retval false Queueing failed.
 */
bool hid_event_queue_wifi(hid_device_t *device, hw_wifi_event_t event,
                          const hw_wifi_network_t *network);

/**
 * @brief Queue a USB hotplug HID event to the owning HID instance queue.
 * @ingroup HIDEvents
 * @param device HID device associated with the event.
 * @param event USB hotplug event to publish (see hw_usb_event_t).
 * @param usb_device Associated device, or NULL for the enumeration-complete
 * marker. Copied by value into the queued event - see hid_usb_t.
 * @retval true Event queued successfully.
 * @retval false Queueing failed.
 */
bool hid_event_queue_usb(hid_device_t *device, hw_usb_event_t event,
                         const hw_usb_device_t *usb_device);

/**
 * @brief Queue a stream-readiness HID event to the owning HID instance
 * queue.
 * @ingroup HIDEvents
 * @param device HID device associated with the event.
 * @param events Readiness event(s) to publish - see sys_iostream_event_t.
 * @retval true Event queued successfully.
 * @retval false Queueing failed.
 */
bool hid_event_queue_iostream(hid_device_t *device,
                              sys_iostream_event_t events);

/**
 * @brief Queue a time HID event to the owning HID instance queue.
 * @ingroup HIDEvents
 * @param device HID device associated with the event.
 * @param date Date/time to publish. Copied by value into the queued
 * event - see hid_time_t.
 * @retval true Event queued successfully.
 * @retval false Queueing failed.
 */
bool hid_event_queue_time(hid_device_t *device, const sys_date_t *date);

/**
 * @brief Queue a custom HID event, from a backend outside the HID module.
 * @ingroup HIDEvents
 * @param device HID device associated with the event, from hid_register().
 * @param kind What happened, in the backend's own terms.
 * @param value Bytes copied into the event, or NULL for none.
 * @param size How many, up to HID_EVENT_CUSTOM_SIZE.
 * @param data The backend's, carried with the event, or NULL.
 * @param free Frees data, or NULL.
 * @retval true Event queued successfully: data is freed with the event.
 * @retval false Queueing failed, or size is too big: data's freed already.
 *
 * data is the event's from this call, whether it's queued or not, so a
 * backend never frees it itself.
 */
bool hid_event_queue_custom(hid_device_t *device, uint32_t kind,
                            const void *value, size_t size, void *data,
                            hid_custom_free_t free);

/**
 * @brief Free a HID event allocated internally by HID queue helpers.
 * @ingroup HIDEvents
 * @param event Event pointer to release.
 *
 * For a one-shot (non-repeating) hid_register_timer() device, freeing its
 * `hid_event_type_timer` event is also what finally deregisters the
 * device - the timer itself already stopped when the event fired, but the
 * hid_device_t pool slot is kept alive until this call, since @p event's
 * `device` field must stay valid until the consumer is done with the
 * event. No separate hid_deregister() call is needed for a one-shot
 * timer; the device is already gone once this returns.
 *
 * A custom event's data is freed with its own free function.
 */
void hid_event_free(hid_event_t *event);

/**
 * @brief Report whether an event's device is still registered as it was when
 * the event was queued.
 * @ingroup HIDEvents
 * @param event An event popped from a HID instance's queue.
 * @return false if its device has been deregistered since, even if its slot
 * has been reused for another registration, or @p event is NULL.
 *
 * An event only points to its device's slot, and slots are reused, so an event
 * queued for one registration could otherwise be taken for the next one's,
 * such as when a consumer deregisters a device and registers another while its
 * events are still queued. Such an event should be freed without being handled.
 */
bool hid_event_current(const hid_event_t *event);

/**
 * @brief Report whether an event is one of a HID instance's own, in use.
 * @ingroup HIDEvents
 * @param instance HID instance, or NULL.
 * @param event An event popped from a queue, which may hold other events as well
 * as HID's, such as a run loop's.
 * @return true if @p event is a slot of @p instance's event pool which is in use,
 * so it can be cast to a `hid_event_t*` and has to be freed with
 * hid_event_free(); false otherwise, including for NULL.
 */
bool hid_event_owned(const hid_t *instance, sys_event_t event);

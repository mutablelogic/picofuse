/**
 * @file device.h
 * @brief HID device lifecycle and polling interface.
 * @ingroup HID
 */
#pragma once
#include <picofuse/hw/gpio.h>
#include <picofuse/hw/wifi.h>
#include <picofuse/sys.h>
#include <stdbool.h>
#include <stdint.h>

/**
 * @brief Maximum number of HID devices tracked by one HID instance.
 * @ingroup HID
 *
 * Override at compile time, for example: `-DHID_DEVICE_CAPACITY=16`.
 */
#ifndef HID_DEVICE_CAPACITY
#define HID_DEVICE_CAPACITY 32u
#endif

/**
 * @brief Size in bytes of the per-device scratch context space embedded in
 * every hid_device_t.
 * @ingroup HID
 *
 * Override at compile time, for example: `-DHID_DEVICE_CONTEXT_SIZE=64`.
 */
#ifndef HID_DEVICE_CONTEXT_SIZE
#define HID_DEVICE_CONTEXT_SIZE 32u
#endif

///////////////////////////////////////////////////////////////////////////////
// TYPES

/**
 * @brief Opaque HID instance handle.
 * @ingroup HID
 */
typedef struct hid_t hid_t;

/**
 * @brief HID child-device descriptor tracked by a HID instance.
 * @ingroup HID
 */
typedef struct hid_device_t hid_device_t;

/**
 * @brief HID device type classification.
 * @ingroup HID
 */
typedef enum {
  hid_type_none = 0,
  hid_type_gpio = 1,
  hid_type_timer = 2,
  hid_type_signal = 3,
  hid_type_evdev = 4,
  hid_type_usb = 5,
  hid_type_wifi = 6,
  hid_type_bluetooth = 7,
  hid_type_infrared = 8,
  hid_type_other = 9,
  hid_type_iostream = 10,
} hid_type_t;

/**
 * @brief Callback operation table for HID device backends.
 * @ingroup HID
 *
 * Each callback returns true on success and false on failure.
 */
typedef struct {
  bool (*init)(hid_device_t *device, void *userdata); ///< Called once, from
                                                       ///< hid_register().
  bool (*read)(hid_device_t *device, void *userdata); ///< Called from
                                                       ///< hid_poll(), per
                                                       ///< polling_interval_ms.
  bool (*deinit)(hid_device_t *device, void *userdata); ///< Called once,
                                                        ///< from
                                                        ///< hid_deregister().
  bool main; ///< read is only called on the main worker (see
             ///< sys_runloop_main()), as SDL's and TinyUSB's must be
} hid_device_callbacks_t;

/**
 * @brief Coarse semantic classification of a HID device.
 * @ingroup HID
 *
 * Unlike hid_type_t (which identifies the backend mechanism, e.g. gpio vs
 * evdev vs timer), this describes what kind of thing the device is to an
 * application. For evdev devices this is determined heuristically from the
 * event/key/axis capability bits the kernel reports for the device node;
 * see hid_evdev_list().
 */
typedef enum {
  hid_class_unknown = 0,
  hid_class_keyboard = 1,
  hid_class_mouse = 2,
  hid_class_joystick = 3,
  hid_class_touchscreen = 4,
  hid_class_sensor = 5,
} hid_class_t;

/**
 * @brief A GPIO input's `debounce_ms` for every edge, however close together
 * (see hid_gpio_config_t).
 * @ingroup HID
 */
#define HID_GPIO_DEBOUNCE_NONE UINT16_MAX

/**
 * @brief A GPIO input's options, for hid_register_gpio() and
 * hid_register_user_button(). Zero for each is its default.
 * @ingroup HID
 */
typedef struct {
  uint8_t bank;         ///< The pin's bank, which is 0 on a Pico
  hw_gpio_mode_t mode;  ///< @ref hw_gpio_input (or @ref hw_gpio_none, for it),
                        ///< @ref hw_gpio_pullup or @ref hw_gpio_pulldown
  bool invert;          ///< `hid_state_on` on a falling edge and `hid_state_off`
                        ///< on a rising one, as for a button which connects the
                        ///< pin to ground, rather than the reverse
  uint16_t debounce_ms; ///< An edge this soon after the last is ignored, as a
                        ///< button's contacts bounce: 0 for 20ms, or
                        ///< @ref HID_GPIO_DEBOUNCE_NONE for every edge, as for
                        ///< a signal from a chip
  uint16_t repeat_interval_ms; ///< While it's held, it's pressed again, with
                               ///< `hid_state_repeat`, this often, or never if 0,
                               ///< or for Caps Lock, Num Lock and Scroll Lock
  uint16_t repeat_delay_ms;    ///< How long it's held before it first repeats:
                               ///< 0 for 500ms
  hid_class_t hid_class;       ///< What it is, as hid_device_info() reports,
                               ///< such as hid_class_joystick for a game's
                               ///< buttons: 0 for hid_class_unknown
} hid_gpio_config_t;

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

/** @name Lifecycle
 * @{ */

/**
 * @brief Initialize a HID device instance.
 * @ingroup HID
 * @param queue Event queue used by this HID instance.
 * @return HID instance, or NULL on failure.
 */
hid_t *hid_init(sys_event_queue_t *queue);

/**
 * @brief Deinitialize a HID device instance.
 * @ingroup HID
 * @param instance HID instance.
 */
void hid_deinit(hid_t *instance);

/**
 * @brief Poll a HID device for pending input.
 * @ingroup HID
 * @param instance HID instance.
 * @retval true Input was processed.
 * @retval false No input was available or the device is invalid.
 *
 * It can be called from any worker, or several at once: a device being read
 * by one is skipped by the others, and one whose callbacks are `main` is only
 * read on the main worker.
 */
bool hid_poll(hid_t *instance);

/** @} */

///////////////////////////////////////////////////////////////////////////////
// METHODS

/** @name Methods
 * @{ */

/**
 * @brief Register a generic HID device using callback operations.
 * @ingroup HID
 * @param instance HID instance that owns the registration.
 * @param name Device name.
 * @param id Device identifier.
 * @param type Device type (backend mechanism) classification.
 * @param hid_class Device semantic classification (see hid_class_t). Pass
 * hid_class_unknown when none applies.
 * @param polling_interval_ms Polling interval in milliseconds for read
 * callbacks. Use 0 to evaluate on every hid_poll() call.
 * @param userdata Opaque user data passed to callback functions.
 * @param callbacks Callback operation table.
 * @return Registered HID device descriptor, or NULL on failure.
 *
 * A worker may poll it as soon as this returns, so a backend whose callbacks
 * need its context registers with hid_register_context() instead.
 */
hid_device_t *hid_register(hid_t *instance, const char *name, uint32_t id,
                           hid_type_t type, hid_class_t hid_class,
                           uint32_t polling_interval_ms, void *userdata,
                           hid_device_callbacks_t callbacks);

/**
 * @brief Register a HID device, with its context already set.
 * @ingroup HID
 * @param context Bytes copied to the start of the device's context (see
 * hid_device_context()) before any callback can run, or NULL.
 * @param context_size How many, at most HID_DEVICE_CONTEXT_SIZE; the rest is
 * zeroed. 0 if @p context is NULL.
 * @return Registered HID device descriptor, or NULL on failure.
 *
 * As hid_register(), whose other parameters it takes. With hid_poll() on
 * any worker, a device can be read as soon as it's registered, so a backend
 * which keeps a handle or its state in the context sets it here rather than
 * after registering.
 */
hid_device_t *hid_register_context(hid_t *instance, const char *name, uint32_t id,
                                   hid_type_t type, hid_class_t hid_class,
                                   uint32_t polling_interval_ms, void *userdata,
                                   const void *context, size_t context_size,
                                   hid_device_callbacks_t callbacks);

/**
 * @brief Register a GPIO pin as HID input: its edges are key events.
 * @ingroup HID
 * @param instance HID instance that owns the GPIO registration.
 * @param pin GPIO pin index, in the config's bank.
 * @param keycode HID keycode reported for this input.
 * @param config Its bank, pull, inversion, debounce and repeat, or `NULL` for
 * the defaults.
 * @param userdata Opaque user data retrievable via hid_device_userdata(). To
 * reach the backing hw_gpio_t* handle instead, use hid_device_handle().
 * @return Registered HID device descriptor, or NULL on failure, including a
 * mode other than an input's.
 *
 * Once an edge's bouncing is over, the pin is read again, so a press or release
 * whose edge was ignored as bounce is still reported, by hid_poll().
 */
hid_device_t *hid_register_gpio(hid_t *instance, uint8_t pin, uint16_t keycode,
                                const hid_gpio_config_t *config, void *userdata);

/**
 * @brief Register an ADC channel as a polling HID metric source.
 * @ingroup HID
 * @param instance HID instance that owns the registration.
 * @param channel ADC channel number (see `hw_adc_gpio_pin()`/
 * `hw_adc_gpio_channel()`). Must be backed by a GPIO pin on the current
 * platform; use @ref hid_register_temperature for the internal
 * temperature-sensor channel instead.
 * @param metric_name Name reported on the published metric event. Must
 * remain valid for the lifetime of the registration (a string literal is
 * fine); NULL defaults to `"raw_16"`.
 * @param num_samples Number of ADC conversions to average per read (see
 * `hw_adc_read_16()`). 0 or 1 takes a single, immediate reading.
 * @param polling_interval_ms Polling interval in milliseconds.
 * @details Passing 0 uses a default interval of 5000 ms.
 * @param userdata Opaque user data retrievable via hid_device_userdata() on
 * the returned device. To reach the backing hw_adc_t* handle instead, use
 * hid_device_handle().
 * @return Registered HID device descriptor, or NULL on failure (for
 * example, if the channel has no GPIO pin).
 *
 * Resolves the channel to its GPIO pin (`hw_adc_gpio_pin()`), reads it on
 * every poll, and publishes a `hid_event_type_metric` event named
 * @p metric_name (0-65535) whenever the value has changed since the last
 * poll, the same change-detection behavior @ref hid_register_temperature
 * itself uses for the internal temperature-sensor channel. No temperature
 * metric is reported here; see @ref hid_register_temperature for that.
 */
hid_device_t *hid_register_adc(hid_t *instance, uint8_t channel,
                               const char *metric_name, uint16_t num_samples,
                               uint32_t polling_interval_ms, void *userdata);

/**
 * @brief Register the internal temperature-sensor channel as a polling HID
 * metric source.
 * @ingroup HID
 * @param instance HID instance that owns the registration.
 * @param polling_interval_ms Polling interval in milliseconds.
 * @details Passing 0 uses a default interval of 5000 ms.
 * @param userdata Opaque user data retrievable via hid_device_userdata() -
 * see hid_register_adc()'s own doc.
 * @return Registered HID device descriptor, or NULL on failure (for
 * example, if the platform has no internal temperature sensor).
 *
 * Reads the internal temperature-sensor ADC channel (see
 * `hw_adc_init_temperature()`), averaged over a fixed number of samples
 * internal to this module, on every poll and publishes a
 * `hid_event_type_metric` `"temp"` (degrees Celsius) event whenever the
 * value has changed since the last poll. See @ref hid_register_adc for a
 * GPIO-pin ADC source with a caller-controlled sample count.
 */
hid_device_t *hid_register_temperature(hid_t *instance,
                                       uint32_t polling_interval_ms,
                                       void *userdata);

/**
 * @brief Register the board's user button as HID input: pressed is
 * `hid_state_on`, and released `hid_state_off`.
 * @ingroup HID
 * @param instance HID instance that owns the registration.
 * @param keycode HID keycode reported for this input.
 * @param config Its debounce, or `NULL` for the default. Its bank, mode and
 * inversion are the board's.
 * @param userdata Opaque user data retrievable via hid_device_userdata().
 * @return Registered HID device descriptor, or NULL on failure, or if the
 * board has no user button which is a GPIO.
 */
hid_device_t *hid_register_user_button(hid_t *instance, uint16_t keycode,
                                       const hid_gpio_config_t *config, void *userdata);

/**
 * @brief Register a timer-backed HID source.
 * @ingroup HID
 * @param instance HID instance that owns the timer registration.
 * @param id Device identifier.
 * @param interval_ms Timer period in milliseconds.
 * @param repeating True for periodic timers, false for one-shot timers.
 * @param userdata Opaque user data retrievable via hid_device_userdata()
 * and forwarded as hid_timer_t.userdata on every event this timer fires.
 * To reach the backing sys_timer_t* handle instead, use
 * hid_device_handle().
 * @return Registered HID device descriptor, or NULL on failure.
 *
 * For @p repeating == false, do not call hid_deregister() once the timer
 * fires - the device is automatically deregistered when its
 * `hid_event_type_timer` event is released with hid_event_free(); see
 * that function's own doc.
 */
hid_device_t *hid_register_timer(hid_t *instance, uint32_t id,
                                 uint32_t interval_ms, bool repeating,
                                 void *userdata);

/**
 * @brief Register an environment-signal HID source.
 * @ingroup HID
 * @param instance HID instance that owns the signal registration.
 * @param userdata Opaque user data retrievable via hid_device_userdata() on
 * the returned device.
 * @return Registered HID device descriptor, or NULL on failure.
 *
 * The signal source captures environment signals and emits
 * `hid_event_type_signal` events when those signals are observed.
 */
hid_device_t *hid_register_signal(hid_t *instance, void *userdata);

/**
 * @brief Register a Wi-Fi connection-state observer.
 * @ingroup HID
 * @param instance HID instance that owns the Wi-Fi registration.
 * @param wifi Already-initialized Wi-Fi handle, from hw_wifi_init_client(),
 * hw_wifi_init_accesspoint(), or hw_wifi_init_device(). HID does not
 * create, own, or deinitialize this handle - only observes it - so
 * whichever part of the program brought the radio up is responsible for
 * eventually calling hw_wifi_deinit() on it.
 * @param userdata Opaque user data retrievable via hid_device_userdata() on
 * the returned device. To reach @p wifi itself instead, use
 * hid_device_handle().
 * @return Registered HID device descriptor, or NULL on failure (for
 * example, if @p wifi is NULL).
 *
 * Attaches a callback to @p wifi via hw_wifi_set_callback() and emits a
 * hid_event_type_wifi event for every status change it reports (joining,
 * connected, disconnected, scan results, errors — see hw_wifi_event_t).
 * hw_wifi_set_callback() replaces whatever callback @p wifi already had
 * attached, if any - this and any other code that also wants to observe
 * @p wifi directly will conflict with each other over that single slot.
 *
 * This registers an observer only; it does not expose scan/connect/
 * disconnect actions. To drive the connection, retrieve @p wifi via
 * `hid_device_handle()` on the returned device and call
 * `hw_wifi_scan()`/`hw_wifi_connect()`/`hw_wifi_disconnect()` directly
 * (mirroring how `hid_type_gpio` devices expose their backing
 * `hw_gpio_t*` the same way).
 *
 * hid_deregister() detaches the callback (equivalent to
 * `hw_wifi_set_callback(wifi, NULL, NULL)`) but leaves @p wifi itself
 * initialized.
 */
hid_device_t *hid_register_wifi(hid_t *instance, hw_wifi_t *wifi,
                                void *userdata);

/**
 * @brief Register a stream-readiness observer.
 * @ingroup HID
 * @param instance HID instance that owns the registration.
 * @param stream Already-open stream, from sys_string_read()/_open(),
 * sys_stdin/sys_stdout, or a hardware-backed stream such as
 * hw_uart_init()'s. HID does not create, own, or close this stream - only
 * observes it - so whichever part of the program opened it is responsible
 * for eventually calling sys_iostream_close() on it.
 * @param userdata Opaque user data retrievable via hid_device_userdata() on
 * the returned device. To reach @p stream itself instead, use
 * hid_device_handle().
 * @return Registered HID device descriptor, or NULL on failure (for
 * example, if @p stream is NULL or its backend doesn't support readiness
 * notifications - see sys_iostream_set_callback()).
 *
 * Attaches a callback to @p stream via sys_iostream_set_callback(), and
 * queues a hid_event_type_iostream event on a poll when it's become ready
 * for reading and/or writing (see sys_iostream_mode_t) since the last -
 * most usefully, when there is data available to read without blocking, or
 * it's ended. However often it's ready between polls, that's one event, with
 * every readiness since; and if there's no room for it, it's queued on a
 * later poll, so none is lost. The first poll queues a read event, for
 * whatever arrived before it was registered. The callback only notes what's
 * ready, so it's safe where a stream calls it from its own thread, or from
 * interrupt context. Like hid_register_wifi(), sys_iostream_set_callback()
 * replaces whatever callback @p stream already had attached, if any.
 *
 * This registers an observer only; it does not read or write @p stream
 * itself. Retrieve it via `hid_device_handle()` on the returned device and
 * call `sys_iostream_read()`/`_write()`/`_peek()` directly.
 *
 * hid_deregister() detaches the callback (equivalent to
 * `sys_iostream_set_callback(stream, NULL, NULL)`) but leaves @p stream
 * itself open.
 */
hid_device_t *hid_register_iostream(hid_t *instance, sys_iostream_t *stream,
                                    void *userdata);

/**
 * @brief How hid_register_evdev() turns a touchscreen's points.
 * @ingroup HID
 */
typedef struct {
  uint16_t rotation; ///< Degrees the picture is turned clockwise on the
                     ///< touchscreen - 0, 90, 180 or 270 - as dev_drm_init()
                     ///< takes it, which its points are turned back from, so
                     ///< they're the picture's. It's the touchscreen's own,
                     ///< which needn't be the display's, as its axes may run
                     ///< another way
  uint16_t width;    ///< The touchscreen's width, in its own points, from 0, or
                     ///< 0 for its axis's range, from where it starts
  uint16_t height;   ///< Its height, or 0 for what the device reports
  bool exclusive;    ///< true to have its events to itself, so nothing else,
                     ///< such as the console or a window system, gets them
                     ///< while it's registered
  uint16_t pointer_rotation; ///< For a mouse: degrees the picture its pointer
                             ///< moves over is turned clockwise - 0, 90, 180
                             ///< or 270 - as dev_drm_init() takes it, so it
                             ///< moves the way it's seen. Its width and
                             ///< height are the picture's, as turned.
  float pointer_speed; ///< For a mouse: how far its pointer moves for each
                       ///< unit the mouse reports, such as 0.5 for half as
                       ///< far, or 0 for 1
} hid_evdev_config_t;

/**
 * @brief Register a Linux input device, through evdev, such as a keyboard or a
 * touchscreen, as HID input.
 * @ingroup HID
 * @param instance HID instance that owns the registration.
 * @param path The device, such as `/dev/input/event0`, or one of its names in
 * `/dev/input/by-id/` or `/dev/input/by-path/`, which don't change between
 * boots as event numbers can. It's opened for reading, which needs root, or
 * membership of the `input` group.
 * @param config How its touches are turned, to match a display which is, or
 * NULL for as they are.
 * @param userdata Opaque user data retrievable via hid_device_userdata().
 * @return Registered HID device descriptor, or NULL if it can't be opened, the
 * rotation's another, it's turned without a size it reports or is given, it's
 * to be exclusive but something else has it so already, or it isn't Linux.
 *
 * It's read when it's readable, on a thread of picofuse's, rather than polled:
 *
 * - A key is a keycode event, as picofuse's keycodes are Linux's: pressed is
 *   `hid_state_on`, released `hid_state_off`, and repeating adds
 *   `hid_state_repeat`, except for Caps Lock, Num Lock and Scroll Lock.
 * - A touchscreen's fingers are touch events, each in a slot of its own, from 0,
 *   at the device's own coordinates: pressed is `hid_state_on`, moved
 *   `hid_state_repeat`, and released `hid_state_off`. A device which follows one
 *   finger is slot 0. Turned, a point (x, y) of a touchscreen W wide and H
 *   high is the picture's (y, W-1-x) at 90, (W-1-x, H-1-y) at 180, and
 *   (H-1-y, x) at 270, the reverse of dev_drm_init()'s.
 *
 * - A mouse's pointer is a touch too, in slot 0: the device keeps where it is,
 *   from the mouse's movements, starting in the middle, within the config's
 *   width and height, or else from 0, turned with the config's
 *   pointer_rotation and at its pointer_speed. Its left button pressed is
 *   `hid_state_on`, released `hid_state_off`, moved while it's pressed
 *   `hid_state_repeat`, and moved while it's not `hid_state_hover`. Its other
 *   buttons are keys.
 *
 * hid_deregister() closes the device.
 */
hid_device_t *hid_register_evdev(hid_t *instance, const char *path,
                                const hid_evdev_config_t *config, void *userdata);

/**
 * @brief Deregister and remove a HID device.
 * @ingroup HID
 * @param instance HID instance that owns the device.
 * @param device HID device handle.
 * @retval true Device was removed.
 * @retval false Instance or device handle was invalid.
 */
bool hid_deregister(hid_t *instance, hid_device_t *device);

/** @} */

///////////////////////////////////////////////////////////////////////////////
// PROPERTIES

/** @name Properties
 * @{ */

/**
 * @brief Enumerate registered HID devices.
 * @ingroup HID
 * @param device Current device pointer, or NULL to get the first device.
 * @return Next device pointer, or NULL when no more devices are available.
 */
hid_device_t *hid_device_next(hid_device_t *device);

/**
 * @brief Get metadata for a registered HID device.
 * @ingroup HID
 * @param device HID device handle.
 * @param out_name Receives device name when non-NULL.
 * @param out_id Receives device id when non-NULL.
 * @param out_type Receives device type when non-NULL.
 * @param out_class Receives device classification when non-NULL. Devices
 * registered with hid_class_unknown (the default choice when no more
 * specific classification applies) report hid_class_unknown here.
 * @retval true Metadata was returned.
 * @retval false Device handle was invalid.
 */
bool hid_device_info(const hid_device_t *device, const char **out_name,
                     uint32_t *out_id, hid_type_t *out_type,
                     hid_class_t *out_class);

/**
 * @brief Get the userdata pointer associated with a registered HID device.
 * @ingroup HID
 * @param device HID device handle.
 * @return Whatever @p userdata the device was registered with (see
 * hid_register() and the various hid_register_*() convenience functions),
 * or NULL when the handle is invalid or no userdata was supplied.
 *
 * This is always the caller's own opaque pointer, uniformly across every
 * registration function - it never aliases a backend's own hardware/system
 * handle (see hid_device_handle() for that).
 */
void *hid_device_userdata(const hid_device_t *device);

/**
 * @brief Get a device's backend-owned handle, if it has one.
 * @ingroup HID
 * @param device HID device handle.
 * @return The device's own backend handle - a `hw_gpio_t*` for
 * hid_type_gpio (including hid_register_user_button()), a `hw_wifi_t*`
 * for hid_type_wifi, a `sys_timer_t*` for hid_type_timer, a
 * `sys_iostream_t*` for hid_type_iostream, or a `hw_adc_t*` for an
 * ADC/temperature device (hid_type_other, hid_class_sensor) - or NULL if
 * the handle is invalid or this device type has no single such handle
 * (e.g. hid_type_signal, or a generic hid_register() device).
 *
 * Distinct from hid_device_userdata(), which always returns the caller's
 * own opaque pointer instead - see its own doc. Intended for driving the
 * backend directly (e.g. hw_gpio_set_mode(), hw_wifi_scan()) alongside the
 * events HID already produces for it.
 */
void *hid_device_handle(const hid_device_t *device);

/**
 * @brief Return a device's own storage, for a backend registered with
 * hid_register() outside the HID module, such as the net module's.
 * @ingroup HID
 * @param device HID device handle.
 * @return HID_DEVICE_CONTEXT_SIZE bytes, aligned for any type and zeroed at
 * registration, or NULL if the handle is invalid.
 *
 * It's the backend's, for its state, or a pointer to it, so a backend needs no
 * globals and keeps userdata for its own caller. Its first pointer is what
 * hid_device_handle() returns, so a backend which has a single handle keeps it
 * there. It's usable from the init callback on, and until deinit returns.
 */
void *hid_device_context(hid_device_t *device);

/** @} */

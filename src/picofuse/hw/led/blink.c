#include "private.h"

///////////////////////////////////////////////////////////////////////////////
// GLOBALS

sys_atomic_t _hw_led_active_blinks;

#ifndef SYSTEM_NAME_PICO
pthread_mutex_t _hw_led_lock = PTHREAD_MUTEX_INITIALIZER;
#endif

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

/** Callback for the blink timer. Flips the desired state and marks the blink as
 * pending. If the blink is non-repeating and has completed its single flip,
 * stops the timer.
 */
static void _hw_led_blink_timer_cb(sys_timer_t *timer) {
  hw_led_t *led = (hw_led_t *)sys_timer_userdata(timer);
  if (led == NULL) {
    return;
  }

  bool stop = false;
  _HW_LED_LOCK();
  if (_hw_led_valid(led)) {
    led->blink.desired = !led->blink.desired;
    led->blink.flip_pending = true;
    if (!led->blink.repeating) {
      led->blink.timer = NULL;
      stop = true;
    }
  }
  _HW_LED_UNLOCK();

  if (stop) {
    // Safe to call from inside its own callback
    sys_timer_deinit(timer);
  }
}

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE (module)

void _hw_led_poll(void) {
  // Fast path: skip the pool scan entirely while nothing has an active
  // blink.
  if (sys_atomic_get(&_hw_led_active_blinks) == 0) {
    return;
  }

  for (size_t i = 0; i < HW_LED_POOL_CAPACITY; i++) {
    hw_led_t *led = &_hw_led_pool[i];

    // A flip another worker's still writing waits for it, and the next poll
    _HW_LED_LOCK();
    bool pending = _hw_led_valid(led) && led->blink.flip_pending && !led->blink.writing;
    bool desired = led->blink.desired;
    uint8_t index = led->blink.index;
    pix_color_t on_color = led->blink.on_color;
    bool finished = pending && led->blink.timer == NULL;
    if (pending) {
      led->blink.flip_pending = false;
      led->blink.writing = true;
    }
    _HW_LED_UNLOCK();

    if (pending) {
      // On, with a real color backend (NeoPixel): apply the captured
      // on_color rather than ops->set(true) - see hw_led_blink()'s own
      // doc on why (ops->set(true) alone would fall back to whatever
      // _hw_led_neopixel_set()'s own "already zeroed by the previous off
      // phase" default is, i.e. plain white, discarding the color this
      // index actually had before the blink started).
      if (desired && led->ops->set_color != NULL) {
        led->ops->set_color(led, index, on_color);
      } else if (led->ops->set != NULL) {
        led->ops->set(led, index, desired);
      }
      _HW_LED_LOCK();
      led->blink.writing = false;
      _HW_LED_UNLOCK();
    }
    if (finished) {
      sys_atomic_dec(&_hw_led_active_blinks);
    }
  }
}

///////////////////////////////////////////////////////////////////////////////
// METHODS

bool hw_led_blink(hw_led_t *led, uint8_t index, uint32_t period_ms,
                  bool repeating) {
  if (!_hw_led_valid(led) || led->ops->set == NULL) {
    return false;
  }

  // Cancel any existing blink on this LED before starting a new one.
  _hw_led_blink_cancel(led);

  // Capture this index's current color (already reported at full
  // brightness - see ops->get_color's own doc, e.g.
  // _hw_led_neopixel_get_color()) before resetting to off below wipes it -
  // NeoPixel's own ops->set(false) zeroes the pixel outright. Black (no
  // color ever set) falls back to white, matching ops->set(true)'s own
  // default for an index that's never been given a real color.
  pix_color_t on_color = PIX_COLOR_WHITE;
  if (led->ops->get_color != NULL) {
    pix_color_t current = led->ops->get_color(led, index);
    if (current != PIX_COLOR_BLACK) {
      on_color = current;
    }
  }

  // Reset the LED to a known-off state before starting the new blink.
  if (!led->ops->set(led, index, false)) {
    return false;
  }

  sys_timer_t *timer = sys_timer_init(period_ms, _hw_led_blink_timer_cb, led);
  if (timer == NULL) {
    return false;
  }

  _HW_LED_LOCK();
  led->blink.index = index;
  led->blink.desired = false;
  led->blink.flip_pending = false;
  led->blink.repeating = repeating;
  led->blink.on_color = on_color;
  led->blink.timer = timer;
  _HW_LED_UNLOCK();

  // Increment the active-blink count before starting the timer, so the fast
  // path in _hw_led_poll() knows there's an active blink.
  sys_atomic_inc(&_hw_led_active_blinks);

  // Schedule the timer to start the blink.
  if (!sys_timer_start(timer)) {
    _HW_LED_LOCK();
    led->blink.timer = NULL;
    _HW_LED_UNLOCK();
    sys_atomic_dec(&_hw_led_active_blinks);
    sys_timer_deinit(timer);
    return false;
  }

  return true;
}

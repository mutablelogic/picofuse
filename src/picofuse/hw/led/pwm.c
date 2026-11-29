#include "led.h"
#include <picofuse/sys.h>

///////////////////////////////////////////////////////////////////////////////
// TYPES

typedef struct {
  hw_pwm_t *pwm;
} _hw_led_pwm_ctx_t;

_Static_assert(sizeof(_hw_led_pwm_ctx_t) <= HW_LED_CONTEXT_SIZE,
               "_hw_led_pwm_ctx_t exceeds HW_LED_CONTEXT_SIZE");

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

static bool _hw_led_pwm_set(hw_led_t *led, uint8_t index, bool enabled) {
  (void)index; // a single PWM channel has no addressable sub-index
  _hw_led_pwm_ctx_t *ctx = _hw_led_context(led);
  // Enabled only once the duty is set, so a failure doesn't run the old one
  if (!hw_pwm_set_duty_percent(ctx->pwm, enabled ? 100.0f : 0.0f)) {
    return false;
  }
  hw_pwm_set_enabled(ctx->pwm, true);
  return true;
}

static bool _hw_led_pwm_clear(hw_led_t *led) {
  return _hw_led_pwm_set(led, 0, false);
}

// hw_pwm_set_duty_percent() already clamps out-of-range values, so percent
// needs no clamping here. It stays enabled at zero, which holds the pin low: on a Pico,
// a new level only takes effect at the end of the period, and disabling it stops the
// output where it is, which can be high.
static bool _hw_led_pwm_set_brightness(hw_led_t *led, uint8_t index,
                                       float percent) {
  (void)index; // a single PWM channel has no addressable sub-index
  _hw_led_pwm_ctx_t *ctx = _hw_led_context(led);
  if (!hw_pwm_set_duty_percent(ctx->pwm, percent)) {
    return false;
  }
  hw_pwm_set_enabled(ctx->pwm, true);
  return true;
}

static const hw_led_ops_t _hw_led_pwm_ops = {
    .set = _hw_led_pwm_set,
    .set_brightness = _hw_led_pwm_set_brightness,
    .clear = _hw_led_pwm_clear,
    .deinit = NULL,
};

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

hw_led_t *hw_led_init_pwm(hw_pwm_t *pwm) {
  sys_debugf("hw", "led_init_pwm: pwm=%p", (void *)pwm);
  if (pwm == NULL) {
    return NULL;
  }

  // The slot first, so the PWM is only touched if there's one
  hw_led_t *led = _hw_led_alloc(&_hw_led_pwm_ops);
  if (led == NULL) {
    return NULL;
  }
  _hw_led_pwm_ctx_t *ctx = _hw_led_context(led);
  ctx->pwm = pwm;

  // PWM-backed LEDs start off, at zero, which holds the pin low, and it's enabled only
  // once that's set
  if (!hw_pwm_set_duty_percent(pwm, 0.0f)) {
    hw_led_deinit(led);
    return NULL;
  }
  hw_pwm_set_enabled(pwm, true);
  return led;
}

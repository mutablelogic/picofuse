#include "led.h"
#include <picofuse/sys.h>

// An RGB LED on three PWM outputs, as a NeoPixel of one: its color is kept,
// with alpha as its brightness, and each channel's duty is its value scaled by
// alpha. Inverted, a duty is the time it's low, for an LED whose common pin is
// its anode, so which is lit by a low output.

///////////////////////////////////////////////////////////////////////////////
// TYPES

typedef struct {
  hw_pwm_t *pwm[3]; // red, green, blue
  pix_color_t color;
  bool invert;
} _hw_led_rgb_ctx_t;

_Static_assert(sizeof(_hw_led_rgb_ctx_t) <= HW_LED_CONTEXT_SIZE,
               "_hw_led_rgb_ctx_t exceeds HW_LED_CONTEXT_SIZE");

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

// Each channel's duty, set before it's enabled, so a failure doesn't run the
// old one. It stays enabled at zero, as hw_led_init_pwm()'s does.
static bool _hw_led_rgb_apply(_hw_led_rgb_ctx_t *ctx, pix_color_t color) {
  uint8_t alpha = pix_color_a(color);
  uint8_t channels[3] = {pix_color_r(color), pix_color_g(color), pix_color_b(color)};
  for (int i = 0; i < 3; i++) {
    float percent = (float)channels[i] * (float)alpha * 100.0f / (255.0f * 255.0f);
    if (!hw_pwm_set_duty_percent(ctx->pwm[i], ctx->invert ? 100.0f - percent : percent)) {
      return false;
    }
    hw_pwm_set_enabled(ctx->pwm[i], true);
  }
  ctx->color = color;
  return true;
}

// On is white at full brightness and off is black, as a NeoPixel's
static bool _hw_led_rgb_set(hw_led_t *led, uint8_t index, bool enabled) {
  (void)index; // one LED
  return _hw_led_rgb_apply(_hw_led_context(led), enabled ? PIX_COLOR_WHITE : 0);
}

static bool _hw_led_rgb_set_color(hw_led_t *led, uint8_t index, pix_color_t color) {
  (void)index;
  return _hw_led_rgb_apply(_hw_led_context(led), color);
}

// Its color at full brightness, whatever its brightness
static pix_color_t _hw_led_rgb_get_color(hw_led_t *led, uint8_t index) {
  (void)index;
  _hw_led_rgb_ctx_t *ctx = _hw_led_context(led);
  return (ctx->color & 0xFFFFFF00u) | 0xFFu;
}

// Its brightness is its alpha, so the color stays
static bool _hw_led_rgb_set_brightness(hw_led_t *led, uint8_t index, float percent) {
  (void)index;
  _hw_led_rgb_ctx_t *ctx = _hw_led_context(led);
  percent = percent < 0.0f ? 0.0f : percent > 100.0f ? 100.0f : percent;
  uint8_t alpha = (uint8_t)(percent / 100.0f * 255.0f + 0.5f);
  return _hw_led_rgb_apply(ctx, (ctx->color & 0xFFFFFF00u) | alpha);
}

static bool _hw_led_rgb_clear(hw_led_t *led) { return _hw_led_rgb_set(led, 0, false); }

static const hw_led_ops_t _hw_led_rgb_ops = {
    .set = _hw_led_rgb_set,
    .set_brightness = _hw_led_rgb_set_brightness,
    .set_color = _hw_led_rgb_set_color,
    .get_color = _hw_led_rgb_get_color,
    .clear = _hw_led_rgb_clear,
    .deinit = NULL,
};

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

hw_led_t *hw_led_init_rgb(hw_pwm_t *red, hw_pwm_t *green, hw_pwm_t *blue, bool invert) {
  sys_debugf("hw", "led_init_rgb: red=%p green=%p blue=%p invert=%d", (void *)red, (void *)green,
             (void *)blue, invert);
  if (red == NULL || green == NULL || blue == NULL || red == green || green == blue ||
      red == blue) {
    return NULL;
  }

  // The slot first, so the PWMs are only touched if there's one
  hw_led_t *led = _hw_led_alloc(&_hw_led_rgb_ops);
  if (led == NULL) {
    return NULL;
  }
  _hw_led_rgb_ctx_t *ctx = _hw_led_context(led);
  ctx->pwm[0] = red;
  ctx->pwm[1] = green;
  ctx->pwm[2] = blue;
  ctx->invert = invert;

  // It starts off
  if (!_hw_led_rgb_apply(ctx, 0)) {
    hw_led_deinit(led);
    return NULL;
  }
  return led;
}

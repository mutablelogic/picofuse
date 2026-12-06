#include "../led/led.h"
#include <picofuse/pix/color.h>
#include <picofuse/sys.h>
#include <string.h>

#include "hardware/clocks.h"
#include "hardware/pio.h"
#include "led_neopixel.pio.h"
#include "pico/time.h"

#define LED_NEOPIXEL_FREQ_HZ 800000.0f // WS2812 bit rate

// How long to wait for TX FIFO space before giving up on a flush - PIO
// output should never actually stall this long, but pio_sm_put_blocking()
// spinning forever with no way out is exactly the class of bug that once
// bit sys_puts() (see sys/pico/puts.c) when a backend's buffer never
// drained: better to fail the write than hang the whole device.
#define LED_NEOPIXEL_FIFO_TIMEOUT_US 3000u

// WS2812's data line must be held low for this long after the last bit
// before the chain actually latches the new pixel values.
#define LED_NEOPIXEL_LATCH_US 80u

///////////////////////////////////////////////////////////////////////////////
// TYPES

// pixels stores one pix_color_t per LED, heap-allocated since led_count is
// only known at init time and won't generally fit in HW_LED_CONTEXT_SIZE
// for a long chain.
typedef struct {
  PIO pio;
  uint sm;
  uint offset;
  uint pin;
  pix_color_t *pixels;
  uint8_t led_count;
} _hw_led_neopixel_ctx_t;

_Static_assert(sizeof(_hw_led_neopixel_ctx_t) <= HW_LED_CONTEXT_SIZE,
              "_hw_led_neopixel_ctx_t exceeds HW_LED_CONTEXT_SIZE");

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

// pix_color_t is 0xRRGGBBAA - WS2812 wants each pixel on the wire as GRB.
// Alpha doubles as this pixel's own brightness scale (see
// hw_led_set_brightness()), not the usual compositing alpha.
//
// Squaring the linear fraction approximates gamma~2 correction - WS2812
// has none of its own, and a linearly scaled duty cycle looks much
// brighter than requested to the human eye.
static inline uint8_t _hw_led_neopixel_scale(uint8_t channel, uint8_t alpha) {
  uint16_t linear = ((uint16_t)channel * alpha) / 255u;
  return (uint8_t)((linear * linear) / 255u);
}

static inline uint32_t _hw_led_neopixel_pack_color(pix_color_t color) {
  uint8_t alpha = pix_color_a(color);
  uint8_t r = _hw_led_neopixel_scale(pix_color_r(color), alpha);
  uint8_t g = _hw_led_neopixel_scale(pix_color_g(color), alpha);
  uint8_t b = _hw_led_neopixel_scale(pix_color_b(color), alpha);
  return ((uint32_t)g << 16) | ((uint32_t)r << 8) | b;
}

// Shifts the whole chain's current pixel buffer out over PIO - every
// hw_led_set()/clear() re-sends the entire chain, since WS2812 has no way
// to address a single LED independently of the ones before it in the
// chain. Bounded by LED_NEOPIXEL_FIFO_TIMEOUT_US per word (see its
// comment) and finished off with the latch delay every WS2812 update
// needs before it takes visible effect.
static bool _hw_led_neopixel_flush(const _hw_led_neopixel_ctx_t *ctx) {
  for (uint8_t i = 0; i < ctx->led_count; i++) {
    uint32_t word = _hw_led_neopixel_pack_color(ctx->pixels[i]);

    uint64_t start = time_us_64();
    while (pio_sm_is_tx_fifo_full(ctx->pio, ctx->sm)) {
      if (time_us_64() - start > LED_NEOPIXEL_FIFO_TIMEOUT_US) {
        return false;
      }
    }
    pio_sm_put(ctx->pio, ctx->sm, word << 8u);
  }

  busy_wait_us(LED_NEOPIXEL_LATCH_US); // short, and maybe in a timer's interrupt
  return true;
}

// The pixels an index is, from first up to but not including last: every one for
// HW_LED_INDEX_ALL, or false if it's out of range
static bool _hw_led_neopixel_range(const _hw_led_neopixel_ctx_t *ctx, uint8_t index,
                                   uint8_t *first, uint8_t *last) {
  if (index == HW_LED_INDEX_ALL) {
    *first = 0;
    *last = ctx->led_count;
    return true;
  }
  if (index >= ctx->led_count) {
    return false;
  }
  *first = index;
  *last = index + 1;
  return true;
}

// A plain on/off toggle always uses white, regardless of whatever color
// was there before - hw_led_set_color() is how a caller sets a specific
// color instead.
static bool _hw_led_neopixel_set(hw_led_t *led, uint8_t index, bool enabled) {
  _hw_led_neopixel_ctx_t *ctx = _hw_led_context(led);
  uint8_t first, last;
  if (!_hw_led_neopixel_range(ctx, index, &first, &last)) {
    return false;
  }

  for (uint8_t i = first; i < last; i++) {
    ctx->pixels[i] = enabled ? PIX_COLOR_WHITE : 0;
  }
  return _hw_led_neopixel_flush(ctx);
}

// Unlike _set(), which only lights an index plain white the first time,
// this replaces the pixel's color outright - full R/G/B/A, alpha included
// (see _hw_led_neopixel_pack_color()'s own doc on alpha doubling as
// brightness).
static bool _hw_led_neopixel_set_color(hw_led_t *led, uint8_t index,
                                       pix_color_t color) {
  _hw_led_neopixel_ctx_t *ctx = _hw_led_context(led);
  uint8_t first, last;
  if (!_hw_led_neopixel_range(ctx, index, &first, &last)) {
    return false;
  }

  for (uint8_t i = first; i < last; i++) {
    ctx->pixels[i] = color;
  }
  return _hw_led_neopixel_flush(ctx);
}

// Backs hw_led_blink()'s own capture of "whatever color this index is
// currently showing" (see led/blink.c). Alpha is masked to full (0xFF)
// rather than returned as-is - it doubles as this pixel's own brightness
// scale (see _hw_led_neopixel_pack_color()'s own doc), not part of the
// color hw_led_set_color() itself set, so a dimmed pixel (via
// hw_led_set_brightness()) still reports its true, undimmed color here.
static pix_color_t _hw_led_neopixel_get_color(hw_led_t *led, uint8_t index) {
  _hw_led_neopixel_ctx_t *ctx = _hw_led_context(led);
  if (index >= ctx->led_count) {
    return PIX_COLOR_BLACK;
  }
  return (ctx->pixels[index] & 0xFFFFFF00u) | 0xFFu;
}

// Leaves R/G/B untouched and only replaces the alpha (brightness) byte, so
// this composes with _set()'s color independently of whatever brightness
// was last set for this index.
static bool _hw_led_neopixel_set_brightness(hw_led_t *led, uint8_t index,
                                            float percent) {
  _hw_led_neopixel_ctx_t *ctx = _hw_led_context(led);
  uint8_t first, last;
  if (!_hw_led_neopixel_range(ctx, index, &first, &last)) {
    return false;
  }

  if (percent < 0.0f) {
    percent = 0.0f;
  } else if (percent > 100.0f) {
    percent = 100.0f;
  }
  uint8_t alpha = (uint8_t)(percent / 100.0f * 255.0f);

  for (uint8_t i = first; i < last; i++) {
    ctx->pixels[i] = (ctx->pixels[i] & 0xFFFFFF00u) | alpha;
  }
  return _hw_led_neopixel_flush(ctx);
}

// Unlike _set(), which only ever touches one index, hw_led_clear() turns
// off every LED in the chain (see the public API doc).
static bool _hw_led_neopixel_clear(hw_led_t *led) {
  _hw_led_neopixel_ctx_t *ctx = _hw_led_context(led);
  memset(ctx->pixels, 0, (size_t)ctx->led_count * sizeof(pix_color_t));
  return _hw_led_neopixel_flush(ctx);
}

static void _hw_led_neopixel_deinit(hw_led_t *led) {
  _hw_led_neopixel_ctx_t *ctx = _hw_led_context(led);
  pio_sm_set_enabled(ctx->pio, ctx->sm, false);
  pio_remove_program_and_unclaim_sm(&led_neopixel_program, ctx->pio, ctx->sm,
                                    ctx->offset);
  sys_free(ctx->pixels);
}

static const hw_led_ops_t _hw_led_neopixel_ops = {
    .set = _hw_led_neopixel_set,
    .set_brightness = _hw_led_neopixel_set_brightness,
    .set_color = _hw_led_neopixel_set_color,
    .get_color = _hw_led_neopixel_get_color,
    .clear = _hw_led_neopixel_clear,
    .deinit = _hw_led_neopixel_deinit,
};

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

hw_led_t *hw_led_init_neopixel(hw_gpio_t *gpio, uint8_t led_count) {
  if (gpio == NULL || led_count == 0) {
    return NULL;
  }

  pix_color_t *pixels = sys_calloc(led_count, sizeof(pix_color_t));
  if (pixels == NULL) {
    return NULL;
  }

  uint pin = hw_gpio_pin(gpio);
  PIO pio;
  uint sm;
  uint offset;
  if (!pio_claim_free_sm_and_add_program_for_gpio_range(
          &led_neopixel_program, &pio, &sm, &offset, pin, 1, true)) {
    sys_free(pixels);
    return NULL;
  }

  led_neopixel_program_init(pio, sm, offset, pin, LED_NEOPIXEL_FREQ_HZ);

  hw_led_t *led = _hw_led_alloc(&_hw_led_neopixel_ops);
  if (led == NULL) {
    pio_sm_set_enabled(pio, sm, false);
    pio_remove_program_and_unclaim_sm(&led_neopixel_program, pio, sm, offset);
    sys_free(pixels);
    return NULL;
  }

  _hw_led_neopixel_ctx_t *ctx = _hw_led_context(led);
  ctx->pio = pio;
  ctx->sm = sm;
  ctx->offset = offset;
  ctx->pin = pin;
  ctx->pixels = pixels;
  ctx->led_count = led_count;

  _hw_led_neopixel_flush(ctx); // chain starts all-off (pixels is zeroed)
  return led;
}

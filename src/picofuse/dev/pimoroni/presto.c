#include "../../pix/private.h"
#include "../st7701/st7701.h"
#include <picofuse/dev/pimoroni/presto.h>
#include <picofuse/sys.h>
#include <hardware/clocks.h>
#include <hardware/psram.h>
#include <pico.h> // the board header, with its PRESTO_ pins
#include <string.h>

// Pimoroni's Presto: its ST7701 at the pins in the SDK's board header, as a pix
// display, and its backlight on PWM. Only built for the pimoroni_presto board -
// see presto_stub.c.
//
// At 240 the display's bitmap is the framebuffer being shown. At 480 it's the
// one which isn't: once it's drawn it's swapped, and the display's ready again
// once it's shown. As only the area which changed is drawn, the other is
// brought up to date first, with the area drawn into the one being shown.

///////////////////////////////////////////////////////////////////////////////
// CONSTANTS

#define PRESTO_PWM_PERIOD_NS 40000u // 25 kHz, which can't be heard

///////////////////////////////////////////////////////////////////////////////
// TYPES

struct dev_presto_t {
  _dev_st7701_t *st7701;
  pix_display_t *display;
  hw_gpio_t *backlight_pin;
  hw_pwm_t *backlight_pwm;
  hw_led_t *backlight;
};

typedef struct {
  _dev_st7701_t *st7701;
  bool swaps;       // at 480, two framebuffers which swap
  pix_point_t last_origin; // the area drawn into the one being shown
  pix_size_t last_size;
} _dev_presto_ctx_t;

_Static_assert(sizeof(_dev_presto_ctx_t) <= PIX_DISPLAY_CONTEXT_SIZE,
               "_dev_presto_ctx_t exceeds PIX_DISPLAY_CONTEXT_SIZE");

///////////////////////////////////////////////////////////////////////////////
// OPS

static _dev_presto_ctx_t *_dev_presto_ctx(pix_display_t *display) {
  return (_dev_presto_ctx_t *)_pix_display_context(display);
}

static pix_bitmap_t *_dev_presto_lock(pix_display_t *display) {
  _PIX_DISPLAY_LOCK();
  _dev_presto_ctx_t *ctx = _dev_presto_ctx(display);
  _dev_st7701_t *st7701 = ctx->st7701;
  _PIX_DISPLAY_UNLOCK();
  if (st7701 == NULL) {
    return NULL;
  }
  uint16_t *back = _dev_st7701_back(st7701);
  size_t stride = (size_t)display->bitmap.size.w * sizeof(uint16_t);

  // What was drawn into the one being shown, so the back one matches it
  if (ctx->swaps && ctx->last_size.w > 0 && ctx->last_size.h > 0) {
    const uint16_t *front = _dev_st7701_front(st7701);
    size_t offset = (size_t)ctx->last_origin.y * display->bitmap.size.w + ctx->last_origin.x;
    for (uint16_t y = 0; y < ctx->last_size.h; y++) {
      size_t row = offset + (size_t)y * display->bitmap.size.w;
      memcpy(back + row, front + row, (size_t)ctx->last_size.w * sizeof(uint16_t));
    }
  }
  display->bitmap.data = back;
  display->bitmap.stride = stride;
  return &display->bitmap;
}

// At 480, the back one shown, once there's something drawn
static void _dev_presto_unlock(pix_display_t *display) {
  _dev_presto_ctx_t *ctx = _dev_presto_ctx(display);
  if (!ctx->swaps || display->drawn_size.w == 0 || display->drawn_size.h == 0) {
    return;
  }
  // The rows written: the area copied in from the one shown, and the area drawn
  int32_t top = display->drawn_origin.y;
  int32_t bottom = top + display->drawn_size.h;
  if (ctx->last_size.h > 0) {
    top = ctx->last_origin.y < top ? ctx->last_origin.y : top;
    int32_t last_bottom = ctx->last_origin.y + ctx->last_size.h;
    bottom = last_bottom > bottom ? last_bottom : bottom;
  }
  ctx->last_origin = display->drawn_origin;
  ctx->last_size = display->drawn_size;
  _dev_st7701_swap(ctx->st7701, (uint16_t)top, (uint16_t)(bottom - top));
}

// Ready once the last swap has happened
static bool _dev_presto_poll(pix_display_t *display) {
  _PIX_DISPLAY_LOCK();
  _dev_st7701_t *st7701 = _dev_presto_ctx(display)->st7701;
  _PIX_DISPLAY_UNLOCK();
  return st7701 != NULL && _dev_st7701_ready(st7701);
}

static void _dev_presto_display_deinit(pix_display_t *display) {
  _PIX_DISPLAY_LOCK();
  _dev_presto_ctx(display)->st7701 = NULL;
  _PIX_DISPLAY_UNLOCK();
}

static const pix_display_ops_t _dev_presto_ops = {
    .lock = _dev_presto_lock,
    .unlock = _dev_presto_unlock,
    .poll = _dev_presto_poll,
    .deinit = _dev_presto_display_deinit,
};

///////////////////////////////////////////////////////////////////////////////
// GLOBALS

// Whether it's started, as there's one, and the system clock isn't changed for
// a second
static bool _dev_presto_started = false;

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

// The system clock set, unless it's 0 or already that, and PSRAM's timing, which
// is in system clock cycles, for it
static bool _dev_presto_clock(uint32_t hz) {
  if (hz == 0 || clock_get_hz(clk_sys) == hz) {
    return true;
  }
  if (!set_sys_clock_hz(hz, false)) {
    return false;
  }
  return !psram_is_available() ||
         (psram_configure_params(PICO_DEFAULT_PSRAM_MAX_FREQ, PICO_DEFAULT_PSRAM_MAX_SELECT,
                                 PICO_DEFAULT_PSRAM_MIN_DESELECT) == PICO_OK &&
          psram_reinitialize() == PICO_OK);
}

static void _dev_presto_free(dev_presto_t *presto) {
  hw_led_clear(presto->backlight);
  hw_led_deinit(presto->backlight);
  hw_pwm_deinit(presto->backlight_pwm);
  hw_gpio_deinit(presto->backlight_pin);
  pix_display_deinit(presto->display);
  _dev_st7701_deinit(presto->st7701);
  sys_free(presto);
}

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

dev_presto_t *dev_presto_init(const dev_presto_config_t *config) {
  dev_presto_config_t defaults = {0};
  if (config == NULL) {
    config = &defaults;
  }
  static const uint32_t clocks[] = {0, 150000000u, 200000000u};
  if ((config->size != dev_presto_size_240 && config->size != dev_presto_size_480) ||
      (config->rotation != 0 && config->rotation != 180) ||
      (unsigned)config->clock >= sizeof(clocks) / sizeof(clocks[0])) {
    return NULL;
  }
  uint16_t size = config->size == dev_presto_size_480 ? 480 : 240;

  // Not a second, and then the system clock, as the panel's timing and the
  // backlight follow it, which is put back if it doesn't start
  if (_dev_presto_started) {
    return NULL;
  }
  uint32_t previous_hz = clock_get_hz(clk_sys);
  if (!_dev_presto_clock(clocks[config->clock])) {
    _dev_presto_clock(previous_hz);
    return NULL;
  }
  dev_presto_t *presto = sys_calloc(1, sizeof(dev_presto_t));
  if (presto == NULL) {
    _dev_presto_clock(previous_hz);
    return NULL;
  }

  // The backlight first, off, so the panel isn't seen starting
  presto->backlight_pin = hw_gpio_init(0, PRESTO_BACKLIGHT_PIN, hw_gpio_pwm);
  bool ok = presto->backlight_pin != NULL;
  if (ok) {
    hw_pwm_config_t pwm = {
        .period_ns = PRESTO_PWM_PERIOD_NS, .duty_percent = 0.0f, .enabled = true};
    presto->backlight_pwm = hw_pwm_init(presto->backlight_pin, NULL, NULL, &pwm);
    presto->backlight =
        presto->backlight_pwm == NULL ? NULL : hw_led_init_pwm(presto->backlight_pwm);
    ok = presto->backlight != NULL;
  }

  // The panel, and the display
  if (ok) {
    _dev_st7701_config_t panel = {
        .d0 = PRESTO_LCD_D0_PIN,
        .hsync = PRESTO_LCD_HSYNC_PIN,
        .sck = PRESTO_LCD_CLK_PIN,
        .sda = PRESTO_LCD_DAT_PIN,
        .cs = PRESTO_LCD_CS_PIN,
        .size = size,
        .rotation = config->rotation,
    };
    presto->st7701 = _dev_st7701_init(&panel);
    ok = presto->st7701 != NULL;
  }
  if (ok) {
    presto->display = _pix_display_alloc(&_dev_presto_ops, (pix_size_t){size, size}, PIX_FMT_RGB565);
    ok = presto->display != NULL;
  }
  if (ok) {
    _PIX_DISPLAY_LOCK();
    _dev_presto_ctx_t *ctx = _dev_presto_ctx(presto->display);
    ctx->st7701 = presto->st7701;
    ctx->swaps = size == 480;
    _PIX_DISPLAY_UNLOCK();

    // After a frame or two, so what was on the panel has gone
    sys_sleep_ms(50);
    ok = hw_led_set(presto->backlight, 0, true);
  }
  if (!ok) {
    _dev_presto_free(presto);
    _dev_presto_clock(previous_hz);
    return NULL;
  }
  _dev_presto_started = true;
  return presto;
}

void dev_presto_deinit(dev_presto_t *presto) {
  if (presto != NULL) {
    _dev_presto_free(presto);
    _dev_presto_started = false;
  }
}

///////////////////////////////////////////////////////////////////////////////
// METHODS

pix_display_t *dev_presto_display(dev_presto_t *presto) {
  return presto == NULL ? NULL : presto->display;
}

hw_led_t *dev_presto_backlight(dev_presto_t *presto) {
  return presto == NULL ? NULL : presto->backlight;
}

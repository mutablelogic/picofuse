#include "../../pix/private.h"
#include "../st7701/st7701.h"
#include <picofuse/dev/pimoroni/presto.h>
#include <picofuse/sys.h>
#include <pico.h> // the board header, with its PRESTO_ pins

// Pimoroni's Presto: its ST7701 at the pins in the SDK's board header, as a pix
// display whose bitmap is the framebuffer being shown, and its backlight on
// PWM. Only built for the pimoroni_presto board - see presto_stub.c.

///////////////////////////////////////////////////////////////////////////////
// CONSTANTS

#define PRESTO_WIDTH 240u
#define PRESTO_HEIGHT 240u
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
  uint16_t *framebuffer;
} _dev_presto_ctx_t;

_Static_assert(sizeof(_dev_presto_ctx_t) <= PIX_DISPLAY_CONTEXT_SIZE,
               "_dev_presto_ctx_t exceeds PIX_DISPLAY_CONTEXT_SIZE");

///////////////////////////////////////////////////////////////////////////////
// OPS

// The framebuffer itself, which is shown as it's drawn, so there's nothing to
// send once it's drawn, and it's always ready
static pix_bitmap_t *_dev_presto_lock(pix_display_t *display) {
  _PIX_DISPLAY_LOCK();
  uint16_t *framebuffer = ((_dev_presto_ctx_t *)_pix_display_context(display))->framebuffer;
  _PIX_DISPLAY_UNLOCK();
  if (framebuffer == NULL) {
    return NULL;
  }
  display->bitmap.data = framebuffer;
  display->bitmap.stride = (size_t)PRESTO_WIDTH * sizeof(uint16_t);
  return &display->bitmap;
}

static void _dev_presto_unlock(pix_display_t *display) {
  (void)display;
}

static void _dev_presto_display_deinit(pix_display_t *display) {
  _PIX_DISPLAY_LOCK();
  ((_dev_presto_ctx_t *)_pix_display_context(display))->framebuffer = NULL;
  _PIX_DISPLAY_UNLOCK();
}

static const pix_display_ops_t _dev_presto_ops = {
    .lock = _dev_presto_lock,
    .unlock = _dev_presto_unlock,
    .poll = NULL,
    .deinit = _dev_presto_display_deinit,
};

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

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

dev_presto_t *dev_presto_init(uint16_t rotation) {
  if (rotation != 0 && rotation != 180) {
    return NULL;
  }
  dev_presto_t *presto = sys_calloc(1, sizeof(dev_presto_t));
  if (presto == NULL) {
    return NULL;
  }

  // The backlight first, off, so the panel isn't seen starting
  presto->backlight_pin = hw_gpio_init(0, PRESTO_BACKLIGHT_PIN, hw_gpio_pwm);
  bool ok = presto->backlight_pin != NULL;
  if (ok) {
    hw_pwm_config_t config = {
        .period_ns = PRESTO_PWM_PERIOD_NS, .duty_percent = 0.0f, .enabled = true};
    presto->backlight_pwm = hw_pwm_init(presto->backlight_pin, NULL, NULL, &config);
    presto->backlight =
        presto->backlight_pwm == NULL ? NULL : hw_led_init_pwm(presto->backlight_pwm);
    ok = presto->backlight != NULL;
  }

  // The panel, and its framebuffer as the display's bitmap
  if (ok) {
    _dev_st7701_config_t config = {
        .d0 = PRESTO_LCD_D0_PIN,
        .hsync = PRESTO_LCD_HSYNC_PIN,
        .sck = PRESTO_LCD_CLK_PIN,
        .sda = PRESTO_LCD_DAT_PIN,
        .cs = PRESTO_LCD_CS_PIN,
        .width = PRESTO_WIDTH,
        .height = PRESTO_HEIGHT,
        .rotation = rotation,
    };
    presto->st7701 = _dev_st7701_init(&config);
    ok = presto->st7701 != NULL;
  }
  if (ok) {
    presto->display = _pix_display_alloc(
        &_dev_presto_ops, (pix_size_t){PRESTO_WIDTH, PRESTO_HEIGHT}, PIX_FMT_RGB565);
    ok = presto->display != NULL;
  }
  if (ok) {
    _PIX_DISPLAY_LOCK();
    ((_dev_presto_ctx_t *)_pix_display_context(presto->display))->framebuffer =
        _dev_st7701_framebuffer(presto->st7701);
    _PIX_DISPLAY_UNLOCK();

    // After a frame or two, so what was on the panel has gone
    sys_sleep_ms(50);
    ok = hw_led_set(presto->backlight, 0, true);
  }
  if (!ok) {
    _dev_presto_free(presto);
    return NULL;
  }
  return presto;
}

void dev_presto_deinit(dev_presto_t *presto) {
  if (presto != NULL) {
    _dev_presto_free(presto);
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

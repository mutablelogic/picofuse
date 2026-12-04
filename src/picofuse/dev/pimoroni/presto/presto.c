#include "../../../hid/private.h"
#include "../../../pix/private.h"
#include "../../st7701/st7701.h"
#include <picofuse/dev/ft6236.h>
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
#define PRESTO_TOUCH_ADDR 0x48u     // not the FT6236's usual 0x38
#define PRESTO_TOUCH_POLL_MS 20u    // see FT6236_HID_MIN_POLLING_INTERVAL_MS

///////////////////////////////////////////////////////////////////////////////
// TYPES

struct dev_presto_t {
  _dev_st7701_t *st7701;
  pix_display_t *display;
  hw_gpio_t *backlight_pin;
  hw_pwm_t *backlight_pwm;
  hw_led_t *backlight;
  hw_gpio_t *buzzer_pin;
  hw_pwm_t *buzzer_pwm;
  hw_buzzer_t *buzzer;
  uint16_t size, rotation;

  // The touchscreen, from the first dev_presto_register_hid(), and its HID
  // device, while it's registered
  hw_gpio_t *touch_sda, *touch_scl, *touch_int;
  hw_deviceio_t *touch_i2c;
  dev_ft6236_t *ft6236;
  hid_t *hid;
  hid_device_t *touch;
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

// The one Presto, and whether it's in use, from before the system clock's
// changed until it's put back, or the Presto's stopped: taken atomically, as a
// second, from another core, mustn't change the clock or clear the one in use
static dev_presto_t _dev_presto;
static sys_atomic_t _dev_presto_used = {0};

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

// A touch, from the panel's 480x480 to the display's pixels and rotation
static void _dev_presto_touch(dev_ft6236_t *ft6236, const hid_touch_t *touch, void *userdata) {
  (void)ft6236;
  hid_device_t *device = userdata;
  dev_presto_t *presto;
  memcpy(&presto, device->context, sizeof(presto));
  int32_t max = ST7701_PANEL_SIZE - 1;
  int32_t x = touch->point.x < 0 ? 0 : touch->point.x > max ? max : touch->point.x;
  int32_t y = touch->point.y < 0 ? 0 : touch->point.y > max ? max : touch->point.y;
  if (presto->rotation == 180) {
    x = max - x;
    y = max - y;
  }
  x = x * presto->size / ST7701_PANEL_SIZE;
  y = y * presto->size / ST7701_PANEL_SIZE;
  hid_event_queue_touch(device, touch->state, (pix_point_t){(int16_t)x, (int16_t)y}, touch->slot,
                        touch->pressure);
}

static bool _dev_presto_touch_read(hid_device_t *device, void *userdata) {
  (void)userdata;
  dev_presto_t *presto;
  memcpy(&presto, device->context, sizeof(presto));
  dev_ft6236_poll(presto->ft6236);
  return true;
}

// From hid_deregister(), or dev_presto_deinit()
static bool _dev_presto_touch_deinit(hid_device_t *device, void *userdata) {
  (void)userdata;
  dev_presto_t *presto;
  memcpy(&presto, device->context, sizeof(presto));
  dev_ft6236_set_callback(presto->ft6236, NULL, NULL);
  presto->touch = NULL;
  presto->hid = NULL;
  return true;
}

static const hid_device_callbacks_t _dev_presto_touch_callbacks = {
    .read = _dev_presto_touch_read,
    .deinit = _dev_presto_touch_deinit,
};

// The touch controller, on its own I2C bus, which isn't reset, as Pimoroni's
// own driver doesn't
// A fresh FT6236 handle for each registration, so the first touch a new one
// sees is a press, even if a finger was down as the last was deregistered; its
// bus and pins are set up the first time
static bool _dev_presto_touch_init(dev_presto_t *presto) {
  if (presto->touch_i2c == NULL) {
    presto->touch_sda = hw_gpio_init(0, PRESTO_TOUCH_SDA_PIN, hw_gpio_i2c);
    presto->touch_scl = hw_gpio_init(0, PRESTO_TOUCH_SCL_PIN, hw_gpio_i2c);
    presto->touch_int = hw_gpio_init(0, PRESTO_TOUCH_INT_PIN, hw_gpio_pullup);
    if (presto->touch_sda == NULL || presto->touch_scl == NULL || presto->touch_int == NULL) {
      return false;
    }
    presto->touch_i2c =
        hw_i2c_init(PRESTO_TOUCH_I2C, PRESTO_TOUCH_ADDR, presto->touch_sda, presto->touch_scl);
    if (presto->touch_i2c == NULL) {
      return false;
    }
  }
  dev_ft6236_deinit(presto->ft6236);
  presto->ft6236 = NULL;
  dev_ft6236_config_t config;
  dev_ft6236_default_config(&config);
  config.int_pin = presto->touch_int;
  presto->ft6236 = dev_ft6236_init(presto->touch_i2c, &config);
  return presto->ft6236 != NULL;
}

static void _dev_presto_touch_free(dev_presto_t *presto) {
  if (presto->touch != NULL) {
    hid_deregister(presto->hid, presto->touch);
  }
  dev_ft6236_deinit(presto->ft6236);
  hw_deviceio_deinit(presto->touch_i2c);
  hw_gpio_deinit(presto->touch_int);
  hw_gpio_deinit(presto->touch_scl);
  hw_gpio_deinit(presto->touch_sda);
  presto->ft6236 = NULL;
  presto->touch_i2c = NULL;
  presto->touch_int = presto->touch_scl = presto->touch_sda = NULL;
}

static void _dev_presto_free(dev_presto_t *presto) {
  _dev_presto_touch_free(presto);
  hw_led_clear(presto->backlight);
  hw_led_deinit(presto->backlight);
  hw_pwm_deinit(presto->backlight_pwm);
  hw_gpio_deinit(presto->backlight_pin);
  hw_buzzer_deinit(presto->buzzer);
  hw_pwm_deinit(presto->buzzer_pwm);
  hw_gpio_deinit(presto->buzzer_pin);
  pix_display_deinit(presto->display);
  _dev_st7701_deinit(presto->st7701);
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
  uint16_t size = config->size == dev_presto_size_480 ? ST7701_PANEL_SIZE : 240;

  // Not a second, and then the system clock, as the panel's timing and the
  // backlight follow it, which is put back if it doesn't start
  uint32_t unused = 0;
  if (!sys_atomic_compare_swap(&_dev_presto_used, &unused, 1)) {
    return NULL; // there's one already
  }
  uint32_t previous_hz = clock_get_hz(clk_sys);
  if (!_dev_presto_clock(clocks[config->clock])) {
    _dev_presto_clock(previous_hz);
    sys_atomic_set(&_dev_presto_used, 0);
    return NULL;
  }
  dev_presto_t *presto = &_dev_presto; // the one, while it's started
  *presto = (dev_presto_t){0};
  presto->size = size;
  presto->rotation = config->rotation;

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

  // The buzzer, silent
  if (ok) {
    hw_pwm_config_t pwm = {
        .period_ns = PRESTO_PWM_PERIOD_NS, .duty_percent = 0.0f, .enabled = true};
    presto->buzzer_pin = hw_gpio_init(0, PRESTO_BUZZER_PIN, hw_gpio_pwm);
    presto->buzzer_pwm =
        presto->buzzer_pin == NULL ? NULL : hw_pwm_init(presto->buzzer_pin, NULL, NULL, &pwm);
    presto->buzzer = presto->buzzer_pwm == NULL ? NULL : hw_buzzer_init_pwm(presto->buzzer_pwm);
    ok = presto->buzzer != NULL;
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
    sys_atomic_set(&_dev_presto_used, 0);
    return NULL;
  }
  return presto;
}

void dev_presto_deinit(dev_presto_t *presto) {
  if (presto != NULL) {
    _dev_presto_free(presto);
    sys_atomic_set(&_dev_presto_used, 0);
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

hw_buzzer_t *dev_presto_buzzer(dev_presto_t *presto) {
  return presto == NULL ? NULL : presto->buzzer;
}

hid_device_t *dev_presto_register_hid(dev_presto_t *presto, hid_t *instance, void *userdata) {
  if (presto == NULL || instance == NULL || presto->touch != NULL) {
    return NULL;
  }
  if (!_dev_presto_touch_init(presto)) {
    _dev_presto_touch_free(presto);
    return NULL;
  }
  hid_device_t *device =
      hid_register(instance, "touch", 0, hid_type_other, hid_class_touchscreen,
                   PRESTO_TOUCH_POLL_MS, userdata, _dev_presto_touch_callbacks);
  if (device == NULL) {
    return NULL;
  }
  memcpy(device->context, &presto, sizeof(presto));
  presto->hid = instance;
  presto->touch = device;
  dev_ft6236_set_callback(presto->ft6236, _dev_presto_touch, device);
  return device;
}

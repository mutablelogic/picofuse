#include <picofuse/hw/buzzer.h>
#include <picofuse/sys.h>

// Two locks. The short one guards a buzzer's timer, and is all the timer's
// callback takes. The calls' one is held across all of hw_buzzer_tone() and
// hw_buzzer_stop(), so two threads can't interleave their cancel, start and
// store, which could leak a timer or start a freed one. It's shared by every
// buzzer, as their calls are short, and needs no memory: a caller waiting on a
// callback, in sys_timer_deinit(), holds it, which the callback never takes.
#ifdef SYSTEM_NAME_PICO
#include "../../sys/pico/sync.h"
#include "pico/mutex.h"
#include <pico.h> // the board header, with its buzzer's pin
// The timer's callback is an interrupt on a Pico, and a PWM's level is only a
// register, so it's silenced within the critical section
#define _HW_BUZZER_LOCK() _sys_sync_pool_lock()
#define _HW_BUZZER_UNLOCK() _sys_sync_pool_unlock()
auto_init_mutex(_hw_buzzer_calls);
#define _HW_BUZZER_CALLS_LOCK() mutex_enter_blocking(&_hw_buzzer_calls)
#define _HW_BUZZER_CALLS_UNLOCK() mutex_exit(&_hw_buzzer_calls)
#else
#include <pthread.h>
// The timer's callback is a thread of its own on a host
static pthread_mutex_t _hw_buzzer_lock = PTHREAD_MUTEX_INITIALIZER;
#define _HW_BUZZER_LOCK() pthread_mutex_lock(&_hw_buzzer_lock)
#define _HW_BUZZER_UNLOCK() pthread_mutex_unlock(&_hw_buzzer_lock)
static pthread_mutex_t _hw_buzzer_calls = PTHREAD_MUTEX_INITIALIZER;
#define _HW_BUZZER_CALLS_LOCK() pthread_mutex_lock(&_hw_buzzer_calls)
#define _HW_BUZZER_CALLS_UNLOCK() pthread_mutex_unlock(&_hw_buzzer_calls)
#endif

///////////////////////////////////////////////////////////////////////////////
// TYPES

struct hw_buzzer_t {
  hw_pwm_t *pwm;
  sys_timer_t *timer; // which silences the tone sounding, or NULL
  hw_gpio_t *own_pin; // the default buzzer's, released with it, or NULL
  hw_pwm_t *own_pwm;  // likewise
};

///////////////////////////////////////////////////////////////////////////////
// GLOBALS

// The board's buzzer pin, from the Pico SDK's board header
#if defined(PRESTO_BUZZER_PIN)
#define _HW_BUZZER_DEFAULT_PIN PRESTO_BUZZER_PIN
#elif defined(ARCHI_BUZZER_PIN)
#define _HW_BUZZER_DEFAULT_PIN ARCHI_BUZZER_PIN
#elif defined(MOTION_2350_PRO_BUZZER_PIN)
#define _HW_BUZZER_DEFAULT_PIN MOTION_2350_PRO_BUZZER_PIN
#elif defined(HELLBENDER_0001_BUZZER_PIN)
#define _HW_BUZZER_DEFAULT_PIN HELLBENDER_0001_BUZZER_PIN
#endif

// The PWM's period until a tone sets one, 25 kHz, which can't be heard
#define _HW_BUZZER_DEFAULT_PERIOD_NS 40000u

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

// At zero, which holds the pin low, and still enabled: on a Pico, disabling it
// stops the output where it is, which can be high
static void _hw_buzzer_silence(hw_buzzer_t *buzzer) {
  hw_pwm_set_duty_percent(buzzer->pwm, 0.0f);
}

// Stops the timer, outside the lock, as its deinit waits for a callback which
// takes it
static void _hw_buzzer_cancel(hw_buzzer_t *buzzer) {
  _HW_BUZZER_LOCK();
  sys_timer_t *timer = buzzer->timer;
  buzzer->timer = NULL;
  _HW_BUZZER_UNLOCK();
  sys_timer_deinit(timer);
}

// The duration's up: silenced, unless another tone's taken over, and the timer's
// released, which is safe within its own callback. There's no userdata once the
// timer's being released, by a tone replacing it or a stop, which silence it
// themselves.
static void _hw_buzzer_timer_cb(sys_timer_t *timer) {
  hw_buzzer_t *buzzer = (hw_buzzer_t *)sys_timer_userdata(timer);
  if (buzzer == NULL) {
    return;
  }
  _HW_BUZZER_LOCK();
  bool current = buzzer->timer == timer;
  if (current) {
    buzzer->timer = NULL;
    _hw_buzzer_silence(buzzer);
  }
  _HW_BUZZER_UNLOCK();
  if (current) {
    sys_timer_deinit(timer);
  }
}

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

hw_buzzer_t *hw_buzzer_init_pwm(hw_pwm_t *pwm) {
  if (pwm == NULL) {
    return NULL;
  }
  hw_buzzer_t *buzzer = sys_malloc(sizeof(hw_buzzer_t));
  if (buzzer == NULL) {
    return NULL;
  }
  *buzzer = (hw_buzzer_t){.pwm = pwm};
  if (!hw_pwm_set_duty_percent(pwm, 0.0f)) {
    sys_free(buzzer);
    return NULL;
  }
  hw_pwm_set_enabled(pwm, true);
  return buzzer;
}

hw_buzzer_t *hw_buzzer_init_default(void) {
  uint8_t gpio = hw_buzzer_gpio_default();
  if (gpio == HW_BUZZER_GPIO_NONE) {
    return NULL;
  }
  hw_gpio_t *pin = hw_gpio_init(0, gpio, hw_gpio_pwm);
  hw_pwm_config_t config = {
      .period_ns = _HW_BUZZER_DEFAULT_PERIOD_NS, .duty_percent = 0.0f, .enabled = true};
  hw_pwm_t *pwm = pin == NULL ? NULL : hw_pwm_init(pin, NULL, NULL, &config);
  hw_buzzer_t *buzzer = pwm == NULL ? NULL : hw_buzzer_init_pwm(pwm);
  if (buzzer == NULL) {
    hw_pwm_deinit(pwm);
    hw_gpio_deinit(pin);
    return NULL;
  }
  buzzer->own_pin = pin;
  buzzer->own_pwm = pwm;
  return buzzer;
}

void hw_buzzer_deinit(hw_buzzer_t *buzzer) {
  if (buzzer == NULL) {
    return;
  }
  hw_buzzer_stop(buzzer);
  hw_pwm_deinit(buzzer->own_pwm);
  hw_gpio_deinit(buzzer->own_pin);
  sys_free(buzzer);
}

///////////////////////////////////////////////////////////////////////////////
// PROPERTIES

uint8_t hw_buzzer_gpio_default(void) {
#if defined(_HW_BUZZER_DEFAULT_PIN)
  return (uint8_t)_HW_BUZZER_DEFAULT_PIN;
#else
  return HW_BUZZER_GPIO_NONE;
#endif
}

///////////////////////////////////////////////////////////////////////////////
// METHODS

// A tone, with the calls' lock held
static bool _hw_buzzer_tone(hw_buzzer_t *buzzer, uint32_t frequency_hz, uint32_t duration_ms) {
  _hw_buzzer_cancel(buzzer);
  if (frequency_hz < HW_BUZZER_FREQUENCY_MIN || frequency_hz > HW_BUZZER_FREQUENCY_MAX) {
    _hw_buzzer_silence(buzzer);
    return false;
  }

  // The timer first, so there's nothing to undo but silence if there isn't one
  sys_timer_t *timer = NULL;
  if (duration_ms > 0) {
    timer = sys_timer_init(duration_ms, _hw_buzzer_timer_cb, buzzer);
    if (timer == NULL) {
      _hw_buzzer_silence(buzzer);
      return false;
    }
  }

  // Silent while the period changes, as on Linux a duty can't be longer than it,
  // then a square wave
  _hw_buzzer_silence(buzzer);
  bool ok = hw_pwm_set_period_ns(buzzer->pwm, 1000000000ull / frequency_hz) &&
            hw_pwm_set_duty_percent(buzzer->pwm, 50.0f);
  if (ok) {
    hw_pwm_set_enabled(buzzer->pwm, true);
  }
  if (ok && timer != NULL) {
    _HW_BUZZER_LOCK();
    buzzer->timer = timer;
    _HW_BUZZER_UNLOCK();
    ok = sys_timer_start(timer);
    if (!ok) {
      _HW_BUZZER_LOCK();
      buzzer->timer = NULL;
      _HW_BUZZER_UNLOCK();
    }
  }
  if (!ok) {
    _hw_buzzer_silence(buzzer);
    sys_timer_deinit(timer);
  }
  return ok;
}

bool hw_buzzer_tone(hw_buzzer_t *buzzer, uint32_t frequency_hz, uint32_t duration_ms) {
  if (buzzer == NULL) {
    return false;
  }
  _HW_BUZZER_CALLS_LOCK();
  bool ok = _hw_buzzer_tone(buzzer, frequency_hz, duration_ms);
  _HW_BUZZER_CALLS_UNLOCK();
  return ok;
}

bool hw_buzzer_stop(hw_buzzer_t *buzzer) {
  if (buzzer == NULL) {
    return false;
  }
  _HW_BUZZER_CALLS_LOCK();
  _hw_buzzer_cancel(buzzer);
  _hw_buzzer_silence(buzzer);
  _HW_BUZZER_CALLS_UNLOCK();
  return true;
}

#include <picofuse/hw.h>
#include <picofuse/sys.h>
#include <test/test.h>
#if defined(SYSTEM_NAME_PICO)
#include <pico.h> // the board's pins
#endif

// The Presto's piezo, or on another Pico, GP2, whose PWM is read back the same
// with nothing on it
#if defined(PRESTO_BUZZER_PIN)
#define BUZZER_PIN PRESTO_BUZZER_PIN
#elif defined(SYSTEM_NAME_PICO)
#define BUZZER_PIN 2
#endif

// The board's own buzzer's pin, or HW_BUZZER_GPIO_NONE
#define DEFAULT_BUZZER_PIN hw_buzzer_gpio_default()

// Buzzer: refused without a PWM or a handle. On a Pimoroni Presto, its piezo
// on GP43, or on another Pico, GP2: a tone's a square wave at its frequency,
// which is silenced, at zero, when its duration's up, or not at all without
// one, or by hw_buzzer_stop(); a tone replaces one sounding, whose timer
// doesn't silence it; a frequency out of range is refused, and silent, and the
// range's ends are made; a scale, C to C, to hear; and tones and stops from
// two threads at once, as short tones end, which neither leak a timer, which
// would run the pool out, nor start one freed.

#if defined(BUZZER_PIN)
static void _check_tone(hw_pwm_t *pwm, uint32_t frequency_hz) {
  uint64_t expect_ns = 1000000000ull / frequency_hz;
  uint64_t period_ns = hw_pwm_get_period_ns(pwm);
  float duty = hw_pwm_get_duty_percent(pwm);
  sys_printf("[hw_042] %uHz period=%uns duty=%d%%\n", (unsigned)frequency_hz,
             (unsigned)period_ns, (int)duty);
  test_assert(period_ns > expect_ns * 99 / 100 && period_ns < expect_ns * 101 / 100);
  test_assert(duty > 49.0f && duty < 51.0f);
  test_assert(hw_pwm_get_enabled(pwm));
}

// Tones of 1 to 3 ms, and stops, from a thread, so they overlap those of
// another, and the timers ending them
#define STRESS_CALLS 2000
typedef struct {
  hw_buzzer_t *buzzer;
  sys_waitgroup_t *wg;
  uint32_t refused; // tones which couldn't start, as without a timer
} _stress_t;

static void _idle(sys_timer_t *timer) { (void)timer; }

static void _stress(void *arg) {
  _stress_t *stress = (_stress_t *)arg;
  for (uint32_t i = 0; i < STRESS_CALLS; i++) {
    if (i % 3 == 2) {
      hw_buzzer_stop(stress->buzzer);
    } else if (!hw_buzzer_tone(stress->buzzer, 2000 + i % 500, 1 + i % 3)) {
      stress->refused++;
    }
  }
  if (stress->wg != NULL) {
    sys_waitgroup_done(stress->wg);
  }
}

static void _buzzer(void) {
  hw_gpio_t *pin = hw_gpio_init(0, BUZZER_PIN, hw_gpio_pwm);
  test_assert(pin != NULL);
  hw_pwm_config_t config = {.period_ns = 40000, .duty_percent = 0.0f, .enabled = true};
  hw_pwm_t *pwm = hw_pwm_init(pin, NULL, NULL, &config);
  test_assert(pwm != NULL);
  hw_buzzer_t *buzzer = hw_buzzer_init_pwm(pwm);
  test_assert(buzzer != NULL);
  test_assert(hw_pwm_get_duty_percent(pwm) == 0.0f);

  // For a duration, then silent
  test_assert(hw_buzzer_tone(buzzer, 440, 200));
  _check_tone(pwm, 440);
  sys_sleep_ms(100);
  test_assert(hw_pwm_get_duty_percent(pwm) > 0.0f);
  sys_sleep_ms(200);
  test_assert(hw_pwm_get_duty_percent(pwm) == 0.0f);

  // Without one, until it's stopped
  test_assert(hw_buzzer_tone(buzzer, 880, 0));
  _check_tone(pwm, 880);
  sys_sleep_ms(300);
  test_assert(hw_pwm_get_duty_percent(pwm) > 0.0f);
  test_assert(hw_buzzer_stop(buzzer));
  test_assert(hw_pwm_get_duty_percent(pwm) == 0.0f);

  // A tone replaces one sounding, whose timer's cancelled
  test_assert(hw_buzzer_tone(buzzer, 523, 100));
  test_assert(hw_buzzer_tone(buzzer, 659, 0));
  sys_sleep_ms(250);
  _check_tone(pwm, 659);
  test_assert(hw_buzzer_stop(buzzer));

  // A frequency out of range is refused, and silent; the range's ends are made
  static const uint32_t refused[] = {0, HW_BUZZER_FREQUENCY_MIN - 1,
                                     HW_BUZZER_FREQUENCY_MAX + 1, 1000000000u};
  for (size_t i = 0; i < sizeof(refused) / sizeof(refused[0]); i++) {
    test_assert(hw_buzzer_tone(buzzer, 440, 0));
    test_assert(!hw_buzzer_tone(buzzer, refused[i], 100));
    test_assert(hw_pwm_get_duty_percent(pwm) == 0.0f);
  }
  test_assert(hw_buzzer_tone(buzzer, HW_BUZZER_FREQUENCY_MIN, 0));
  _check_tone(pwm, HW_BUZZER_FREQUENCY_MIN);
  test_assert(hw_buzzer_tone(buzzer, HW_BUZZER_FREQUENCY_MAX, 0));
  _check_tone(pwm, HW_BUZZER_FREQUENCY_MAX);
  test_assert(hw_buzzer_stop(buzzer));

  // C major, each note 150 ms and a 50 ms gap
  static const uint32_t scale[] = {262, 294, 330, 349, 392, 440, 494, 523};
  for (size_t i = 0; i < sizeof(scale) / sizeof(scale[0]); i++) {
    test_assert(hw_buzzer_tone(buzzer, scale[i], 150));
    sys_sleep_ms(200);
  }
  test_assert(hw_pwm_get_duty_percent(pwm) == 0.0f);

  // From two threads at once, then every timer's back: a tone of each of the
  // pool's would fail if one had leaked
  sys_waitgroup_t *wg = sys_waitgroup_init();
  test_assert(wg != NULL && sys_waitgroup_add(wg, 1));
  _stress_t other = {.buzzer = buzzer, .wg = wg}, mine = {.buzzer = buzzer};
  test_assert(sys_thread_create(_stress, &other));
  _stress(&mine);
  sys_waitgroup_wait(wg);
  sys_waitgroup_deinit(wg);
  sys_printf("[hw_042] two threads: %u and %u tones refused\n", (unsigned)other.refused,
             (unsigned)mine.refused);
  test_assert(other.refused == 0 && mine.refused == 0);
  test_assert(hw_buzzer_stop(buzzer));
  sys_sleep_ms(10);
  sys_timer_t *timers[SYS_TIMER_CAPACITY] = {0};
  size_t free_timers = 0;
  while (free_timers < SYS_TIMER_CAPACITY &&
         (timers[free_timers] = sys_timer_init(1000, _idle, NULL)) != NULL) {
    free_timers++;
  }
  for (size_t i = 0; i < free_timers; i++) {
    sys_timer_deinit(timers[i]);
  }
  sys_printf("[hw_042] %u of %u timers free\n", (unsigned)free_timers,
             (unsigned)SYS_TIMER_CAPACITY);
  test_assert(free_timers == SYS_TIMER_CAPACITY);
  test_assert(hw_pwm_get_duty_percent(pwm) == 0.0f);

  // Silenced as it's released, mid-tone
  test_assert(hw_buzzer_tone(buzzer, 440, 0));
  hw_buzzer_deinit(buzzer);
  test_assert(hw_pwm_get_duty_percent(pwm) == 0.0f);
  hw_pwm_deinit(pwm);
  hw_gpio_deinit(pin);
}
#endif

test_main_hw(0) {
  test_assert(hw_buzzer_init_pwm(NULL) == NULL);
  test_assert(!hw_buzzer_tone(NULL, 440, 100));
  test_assert(!hw_buzzer_stop(NULL));
  hw_buzzer_deinit(NULL);

  // The board's own, which sounds, on the boards with one, and none elsewhere
  hw_buzzer_t *board = hw_buzzer_init_default();
  if (DEFAULT_BUZZER_PIN != HW_BUZZER_GPIO_NONE) {
    sys_printf("[hw_042] the board's buzzer is on GP%u\n", (unsigned)DEFAULT_BUZZER_PIN);
    test_assert(board != NULL);
    test_assert(hw_buzzer_tone(board, 880, 100));
    sys_sleep_ms(150);
  } else {
    test_assert(board == NULL);
  }
  hw_buzzer_deinit(board);

#if defined(BUZZER_PIN)
  _buzzer();
#else
  sys_printf("[hw_042] no buzzer on this board\n");
#endif
}

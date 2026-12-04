#include <picofuse/hw.h>
#include <picofuse/sys.h>
#include <test/test.h>
#if defined(SYSTEM_NAME_PICO)
#include <pico.h> // the board's pins
#endif

// Buzzer: refused without a PWM, a handle or a frequency. On a Pimoroni
// Presto, its piezo on GP43: a tone's a square wave at its frequency, which is
// silenced, at zero, when its duration's up, or not at all without one, or by
// hw_buzzer_stop(); a tone replaces one sounding, whose timer doesn't silence
// it; and a scale, C to C, to hear.

#if defined(PRESTO_BUZZER_PIN)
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

static void _buzzer(void) {
  hw_gpio_t *pin = hw_gpio_init(0, PRESTO_BUZZER_PIN, hw_gpio_pwm);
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

  // A frequency of 0 is refused, and silent
  test_assert(hw_buzzer_tone(buzzer, 440, 0));
  test_assert(!hw_buzzer_tone(buzzer, 0, 100));
  test_assert(hw_pwm_get_duty_percent(pwm) == 0.0f);

  // C major, each note 150 ms and a 50 ms gap
  static const uint32_t scale[] = {262, 294, 330, 349, 392, 440, 494, 523};
  for (size_t i = 0; i < sizeof(scale) / sizeof(scale[0]); i++) {
    test_assert(hw_buzzer_tone(buzzer, scale[i], 150));
    sys_sleep_ms(200);
  }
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

#if defined(PRESTO_BUZZER_PIN)
  _buzzer();
#else
  sys_printf("[hw_042] no buzzer on this board\n");
#endif
}

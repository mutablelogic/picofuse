/**
 * @file buzzer.h
 * @brief Support for a piezo buzzer on a PWM output.
 * @defgroup Buzzer Buzzer
 * @ingroup Hardware
 *
 * A buzzer sounds a tone, a square wave at a frequency, for a duration, as a
 * PWM LED is lit: it's given a PWM output, which it borrows, or it's the
 * board's own, from hw_buzzer_init_default().
 * hw_buzzer_tone() returns at once, and a timer silences it when the duration's
 * up. Its calls can be made from several threads at once, one after another,
 * but not from an interrupt.
 * @code
 * hw_buzzer_t *buzzer = hw_buzzer_init_pwm(pwm);
 * if (buzzer != NULL) {
 *   hw_buzzer_tone(buzzer, 440, 200); // A for 200 ms
 * }
 * @endcode
 */
#pragma once
#include "pwm.h"
#include <stdbool.h>
#include <stdint.h>

///////////////////////////////////////////////////////////////////////////////
// CONSTANTS

/**
 * @brief The lowest frequency of a tone, in hertz.
 * @ingroup Buzzer
 */
#define HW_BUZZER_FREQUENCY_MIN 20u

/**
 * @brief The highest frequency of a tone, in hertz.
 * @ingroup Buzzer
 */
#define HW_BUZZER_FREQUENCY_MAX 20000u

/**
 * @brief Value returned when the board has no buzzer.
 * @ingroup Buzzer
 */
#define HW_BUZZER_GPIO_NONE 0xFFu

///////////////////////////////////////////////////////////////////////////////
// TYPES

/**
 * @brief Opaque buzzer handle.
 * @ingroup Buzzer
 * @headerfile buzzer.h hw/hw.h
 */
typedef struct hw_buzzer_t hw_buzzer_t;

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

/** @name Lifecycle
 * @{ */

/**
 * @brief Initialize a buzzer on a PWM output, which is silent.
 * @ingroup Buzzer
 * @param pwm PWM handle for the buzzer's pin, which is borrowed, so has to
 * outlive the buzzer, and is deinitialized by the caller. On a Pico, the other
 * channel of its slice shares its period, so shouldn't be used for anything
 * else.
 * @return Buzzer handle, or `NULL` when @p pwm is `NULL` or it fails.
 */
hw_buzzer_t *hw_buzzer_init_pwm(hw_pwm_t *pwm);

/**
 * @brief Initialize the board's buzzer, which is silent.
 * @ingroup Buzzer
 * @return Buzzer handle, or `NULL` when the board has none, as on a Mac or
 * Linux, or it fails. Its pin and PWM are its own, and are released with it.
 *
 * The pin is hw_buzzer_gpio_default()'s.
 */
hw_buzzer_t *hw_buzzer_init_default(void);

/**
 * @brief Deinitialize a buzzer, which silences it.
 * @ingroup Buzzer
 * @param buzzer Buzzer handle, or `NULL`.
 */
void hw_buzzer_deinit(hw_buzzer_t *buzzer);

/** @} */

///////////////////////////////////////////////////////////////////////////////
// PROPERTIES

/** @name Properties
 * @{ */

/**
 * @brief Return the board's buzzer pin, which hw_buzzer_init_default() uses.
 * @ingroup Buzzer
 * @return The pin the Pico SDK's board header gives, as on a Pimoroni Presto,
 * or @ref HW_BUZZER_GPIO_NONE when the board has no buzzer, as on a Mac or
 * Linux.
 */
uint8_t hw_buzzer_gpio_default(void);

/** @} */

///////////////////////////////////////////////////////////////////////////////
// METHODS

/** @name Methods
 * @{ */

/**
 * @brief Sound a tone, which replaces any that's sounding.
 * @ingroup Buzzer
 * @param buzzer Buzzer handle.
 * @param frequency_hz Its frequency, in hertz, from @ref HW_BUZZER_FREQUENCY_MIN
 * to @ref HW_BUZZER_FREQUENCY_MAX, which are heard, and which a Pico's PWM
 * makes at any of its clocks.
 * @param duration_ms How long it sounds for, in milliseconds, or 0 until
 * hw_buzzer_stop(). It returns at once, and a timer silences it.
 * @retval true It's sounding.
 * @retval false The handle is `NULL`, the frequency is out of range or can't
 * be made, or there's no timer free, and it's silent.
 */
bool hw_buzzer_tone(hw_buzzer_t *buzzer, uint32_t frequency_hz, uint32_t duration_ms);

/**
 * @brief Silence a buzzer.
 * @ingroup Buzzer
 * @param buzzer Buzzer handle.
 * @return `false` if the handle is `NULL`.
 */
bool hw_buzzer_stop(hw_buzzer_t *buzzer);

/** @} */

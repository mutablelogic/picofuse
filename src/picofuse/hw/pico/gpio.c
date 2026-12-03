#include "../../sys/pico/sync.h"
#include <hardware/adc.h>
#include <hardware/gpio.h>
#include <hardware/uart.h>
#include <pico.h>
#include <picofuse/hw.h>
#include <picofuse/sys.h>
#include <string.h>

// A board header which defines PICO_USER_SW_PIN itself wins. Otherwise,
// recognize the pico-sdk's own boards' user button macros, as each board's
// header (src/boards/include/boards/) names its own, and picofuse ships no
// board headers of its own.
//
// The *_RESET_SW_PIN macros of Pimoroni's Badger 2350, Blinky 2350 and Tufty
// 2350 are left out: they're the reset button, wired for long-press detection,
// not a button an app can use. Two others are deliberately excluded too:
// - PI500_RP2040_POWER_BUTTON_PIN is wired to power control, and that
//   board's own header warns against even reading it ("DO NOT SCAN OR YOU
//   WON'T BE ABLE TO TURN THE PI500 ON!").
// - metrotech_xerxes_rp2040.h's USR_SW_PIN/USR_BTN_PIN are two competing,
//   uncommented macros on the same board with no "USER" qualifier -
//   unlike every other name here, there's nothing confirming either one
//   is a genuine momentary pushbutton rather than e.g. a toggle switch.
#ifndef PICO_USER_SW_PIN
#if defined(BADGER2040_USER_SW_PIN)
#define PICO_USER_SW_PIN BADGER2040_USER_SW_PIN
#elif defined(EXPLORER_USER_SW_PIN)
#define PICO_USER_SW_PIN EXPLORER_USER_SW_PIN
#elif defined(INTERSTATE75_USER_SW_PIN)
#define PICO_USER_SW_PIN INTERSTATE75_USER_SW_PIN
#elif defined(KEYBOW2040_USER_SW_PIN)
#define PICO_USER_SW_PIN KEYBOW2040_USER_SW_PIN
#elif defined(MOTOR2040_USER_SW_PIN)
#define PICO_USER_SW_PIN MOTOR2040_USER_SW_PIN
#elif defined(PICOLIPO_USER_SW_PIN)
#define PICO_USER_SW_PIN PICOLIPO_USER_SW_PIN
#elif defined(PIMORONI_PICO_LIPO2_USER_SW_PIN)
#define PICO_USER_SW_PIN PIMORONI_PICO_LIPO2_USER_SW_PIN
#elif defined(PIMORONI_PICO_LIPO2XL_W_USER_SW_PIN)
#define PICO_USER_SW_PIN PIMORONI_PICO_LIPO2XL_W_USER_SW_PIN
#elif defined(PIMORONI_PICO_PLUS2_USER_SW_PIN)
#define PICO_USER_SW_PIN PIMORONI_PICO_PLUS2_USER_SW_PIN
#elif defined(PIMORONI_PICO_PLUS2_W_USER_SW_PIN)
#define PICO_USER_SW_PIN PIMORONI_PICO_PLUS2_W_USER_SW_PIN
#elif defined(PLASMA2040_USER_SW_PIN)
#define PICO_USER_SW_PIN PLASMA2040_USER_SW_PIN
#elif defined(PLASMA2350_USER_SW_PIN)
#define PICO_USER_SW_PIN PLASMA2350_USER_SW_PIN
#elif defined(PRESTO_USER_SW_PIN)
#define PICO_USER_SW_PIN PRESTO_USER_SW_PIN
#elif defined(SERVO2040_USER_SW_PIN)
#define PICO_USER_SW_PIN SERVO2040_USER_SW_PIN
#elif defined(SPARKFUN_IOTREDBOARD_RP2350_USER_SW_PIN)
#define PICO_USER_SW_PIN SPARKFUN_IOTREDBOARD_RP2350_USER_SW_PIN
#elif defined(TINY2040_USER_SW_PIN)
#define PICO_USER_SW_PIN TINY2040_USER_SW_PIN
#elif defined(TINY2350_USER_SW_PIN)
#define PICO_USER_SW_PIN TINY2350_USER_SW_PIN
#elif defined(TINYFX_USER_SW_PIN)
#define PICO_USER_SW_PIN TINYFX_USER_SW_PIN
#elif defined(TUFTY2040_USER_SW_PIN)
#define PICO_USER_SW_PIN TUFTY2040_USER_SW_PIN
#elif defined(WEACT_STUDIO_RP2350B_USER_SW_PIN)
#define PICO_USER_SW_PIN WEACT_STUDIO_RP2350B_USER_SW_PIN
#elif defined(WEACT_STUDIO_USER_SW_PIN)
#define PICO_USER_SW_PIN WEACT_STUDIO_USER_SW_PIN
#elif defined(ADAFRUIT_FRUIT_JAM_BOOT_BUTTON_PIN)
#define PICO_USER_SW_PIN ADAFRUIT_FRUIT_JAM_BOOT_BUTTON_PIN
#elif defined(ADAFRUIT_MACROPAD_BUTTON_PIN)
#define PICO_USER_SW_PIN ADAFRUIT_MACROPAD_BUTTON_PIN
#elif defined(VCC_GND_YD_RP2040_BUTTON_PIN)
#define PICO_USER_SW_PIN VCC_GND_YD_RP2040_BUTTON_PIN
#endif
#endif

///////////////////////////////////////////////////////////////////////////////
// TYPES

struct hw_gpio_t {
  uint8_t pin;
  uint64_t mask;
  hw_gpio_mode_t mode;
  hw_gpio_callback_t volatile callback; // or NULL, and its edges don't interrupt
  void *volatile userdata;
  uint8_t irq_core;  // the core its edges interrupt, plus one, or 0
  sys_atomic_t busy; // its callback's being called
};

///////////////////////////////////////////////////////////////////////////////
// GLOBALS

static struct hw_gpio_t pins[NUM_BANK0_GPIOS] = {0};

///////////////////////////////////////////////////////////////////////////////
// FORWARD DECLARATIONS

static void _hw_gpio_callback(uint pin, uint32_t events);
static void _hw_gpio_irq_update(hw_gpio_t *gpio);

/** @brief Validate the GPIO pin. */
static inline bool _hw_gpio_valid(const hw_gpio_t *gpio) {
  return gpio && gpio->pin < NUM_BANK0_GPIOS && gpio->mask != 0;
}

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

/**
 * @brief Initialize a GPIO pin with the specified mode.
 */
hw_gpio_t *hw_gpio_init(uint8_t bank, uint8_t pin, hw_gpio_mode_t mode) {
  sys_debugf("hw", "gpio_init: bank=%u pin=%u mode=%u", bank, pin, mode);
  if (bank != 0 || pin >= hw_gpio_count(bank)) {
    return NULL;
  }

  // pins[] has no kernel/hardware-level exclusivity of its own (unlike,
  // say, Linux's gpiochip line requests) - without this check, a second
  // hw_gpio_init() on a pin some other still-open handle already owns
  // would silently reconfigure out from under it rather than being
  // rejected, the same class of bug _hw_deviceio_alloc()/_hw_led_alloc()
  // guard against for their own pools. Held for the whole call, not just
  // the mask check, so a concurrent claim on the other core can't
  // interleave with this one's own hardware setup below.
  _sys_sync_pool_lock();
  if (pins[pin].mask != 0) {
    _sys_sync_pool_unlock();
    return NULL;
  }

  // Initialize the GPIO pin using the Pico SDK
  gpio_init(pin);

  // Initialize the GPIO pin
  hw_gpio_t *gpio = &pins[pin];
  gpio->mask = (1ULL << pin);
  gpio->pin = pin;
  gpio->mode = mode;

  // Set the GPIO mode
  if (mode > 0) {
    hw_gpio_set_mode(gpio, mode);
  }
  _sys_sync_pool_unlock();

  // Return the initialized GPIO
  return gpio;
}

/**
 * @brief Initialize the board's default user-button GPIO pin, if known.
 */
hw_gpio_t *hw_gpio_init_userbutton(void) {
#if defined(PICO_USER_SW_PIN)
  return hw_gpio_init(0, PICO_USER_SW_PIN, hw_gpio_pullup);
#else
  return NULL;
#endif
}

/**
 * @brief Deinitialize and release a GPIO pin.
 */
void hw_gpio_deinit(hw_gpio_t *gpio) {
  sys_debugf("hw", "gpio_deinit: gpio=%p", gpio);
  if (!_hw_gpio_valid(gpio)) {
    return;
  }
  gpio->callback = NULL;
  _hw_gpio_irq_update(gpio);
  while (sys_atomic_get(&gpio->busy) != 0) {
    tight_loop_contents();
  }
  gpio_deinit(gpio->pin);
  memset(gpio, 0, sizeof(hw_gpio_t));
}

/**
 * @brief Get the logical pin number for a GPIO handle.
 */
uint8_t hw_gpio_pin(const hw_gpio_t *gpio) {
  sys_assert(_hw_gpio_valid(gpio));
  return gpio->pin;
}

/**
 * @brief Get the GPIO bank number for a GPIO handle.
 */
uint8_t hw_gpio_bank(const hw_gpio_t *gpio) {
  (void)gpio;
  return 0; // Pico only supports bank 0
}

///////////////////////////////////////////////////////////////////////////////
// PUBLIC METHODS

// Its interrupt's off while the callback's changed, on whichever core it
// was on, and one being called there finishes first, so the one which comes
// next has the callback and its userdata together
bool hw_gpio_set_callback(hw_gpio_t *gpio, hw_gpio_callback_t callback, void *userdata) {
  if (!_hw_gpio_valid(gpio)) {
    return false;
  }
  gpio->callback = NULL;
  _hw_gpio_irq_update(gpio);
  while (sys_atomic_get(&gpio->busy) != 0) {
    tight_loop_contents();
  }
  gpio->userdata = userdata;
  gpio->callback = callback;
  _hw_gpio_irq_update(gpio);
  return true;
}

/**
 * @brief Get the total number of available GPIO pins for a given bank.
 */
uint8_t hw_gpio_count(uint8_t bank) {
  // Pico only supports bank 0
  if (bank != 0) {
    return 0;
  }

  if (NUM_BANK0_GPIOS > UINT8_MAX) {
    return UINT8_MAX;
  }

  return (uint8_t)NUM_BANK0_GPIOS;
}

/**
 * @brief Get the current mode configuration of a GPIO pin.
 */
hw_gpio_mode_t hw_gpio_get_mode(const hw_gpio_t *gpio) {
  sys_assert(gpio && gpio->mask != 0);

  gpio_function_t f = gpio_get_function(gpio->pin);
  switch (f) {
  case GPIO_FUNC_NULL:
    return hw_gpio_adc; // Default to ADC if no function set
  case GPIO_FUNC_SPI:
    return hw_gpio_spi;
  case GPIO_FUNC_I2C:
    return hw_gpio_i2c;
  case GPIO_FUNC_UART:
    return hw_gpio_uart;
#ifdef GPIO_FUNC_UART_AUX
  case GPIO_FUNC_UART_AUX:
    return hw_gpio_uart;
#endif
  case GPIO_FUNC_PWM:
    return hw_gpio_pwm;
  case GPIO_FUNC_SIO:
    if (gpio_get_dir(gpio->pin) == GPIO_IN) {
      if (gpio_is_pulled_up(gpio->pin)) {
        return hw_gpio_pullup;
      } else if (gpio_is_pulled_down(gpio->pin)) {
        return hw_gpio_pulldown;
      } else {
        return hw_gpio_input;
      }
    } else {
      return hw_gpio_output;
    }
  default:
    // Unsupported or unknown function
    return hw_gpio_unknown;
  }
}

/**
 * @brief Set the current mode configuration of a GPIO pin.
 */
void hw_gpio_set_mode(hw_gpio_t *gpio, hw_gpio_mode_t mode) {
  if (!_hw_gpio_valid(gpio)) {
    return;
  }

  // Set GPIO pin to SIO, its interrupt off until it's an input again
  gpio->mode = mode;
  gpio_set_irq_enabled(gpio->pin, GPIO_IRQ_EDGE_RISE | GPIO_IRQ_EDGE_FALL, false);
  gpio_init(gpio->pin);

  // Set the GPIO mode
  switch (mode) {
  case hw_gpio_none:
    return; // No function set, do nothing
  case hw_gpio_input:
    gpio_set_dir(gpio->pin, GPIO_IN);
    gpio_set_pulls(gpio->pin, false, false);
    _hw_gpio_irq_update(gpio);
    break;
  case hw_gpio_pullup:
    gpio_set_pulls(gpio->pin, true, false);
    _hw_gpio_irq_update(gpio);
    break;
  case hw_gpio_pulldown:
    gpio_set_dir(gpio->pin, GPIO_IN);
    gpio_set_pulls(gpio->pin, false, true);
    _hw_gpio_irq_update(gpio);
    break;
  case hw_gpio_output:
    gpio_set_dir(gpio->pin, GPIO_OUT);
    break;
  case hw_gpio_spi:
    gpio_set_function(gpio->pin, GPIO_FUNC_SPI);
    break;
  case hw_gpio_i2c:
    gpio_set_function(gpio->pin, GPIO_FUNC_I2C);
    gpio_set_pulls(gpio->pin, true, false);
    break;
  case hw_gpio_uart:
    gpio_set_function(gpio->pin, GPIO_FUNC_UART);
    break;
  case hw_gpio_pwm:
    gpio_set_function(gpio->pin, GPIO_FUNC_PWM);
    break;
  case hw_gpio_adc:
    adc_gpio_init(gpio->pin);
    break;
  default:
    sys_panicf("Invalid GPIO mode");
    break;
  }
}

/**
 * @brief Read the current state of a GPIO pin.
 */
bool hw_gpio_get(const hw_gpio_t *gpio) {
  sys_assert(_hw_gpio_valid(gpio));
  return gpio_get(gpio->pin);
}

/**
 * @brief Set the state of a GPIO pin.
 */
void hw_gpio_set(hw_gpio_t *gpio, bool value) {
  sys_assert(_hw_gpio_valid(gpio));
  gpio_put(gpio->pin, value);
}

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

// Its edges' interrupt off on a core, which needn't be this one, as each
// core has its own enables
static void _hw_gpio_irq_off(uint pin, uint core) {
  io_bank0_irq_ctrl_hw_t *ctrl =
      core != 0 ? &io_bank0_hw->proc1_irq_ctrl : &io_bank0_hw->proc0_irq_ctrl;
  hw_clear_bits(&ctrl->inte[pin / 8],
                (uint32_t)(GPIO_IRQ_EDGE_RISE | GPIO_IRQ_EDGE_FALL) << (4 * (pin % 8)));
}

// An input with a callback interrupts on its edges, on the core which set
// it, and otherwise doesn't, on whichever core it did
static void _hw_gpio_irq_update(hw_gpio_t *gpio) {
  bool input = gpio->mode == hw_gpio_input || gpio->mode == hw_gpio_pullup ||
               gpio->mode == hw_gpio_pulldown;
  uint core = get_core_num();
  if (input && gpio->callback != NULL) {
    if (gpio->irq_core != 0 && gpio->irq_core != core + 1) {
      _hw_gpio_irq_off(gpio->pin, gpio->irq_core - 1u);
    }
    gpio_set_irq_enabled_with_callback(gpio->pin, GPIO_IRQ_EDGE_RISE | GPIO_IRQ_EDGE_FALL,
                                       true, &_hw_gpio_callback);
    gpio->irq_core = (uint8_t)(core + 1);
  } else if (gpio->irq_core != 0) {
    _hw_gpio_irq_off(gpio->pin, gpio->irq_core - 1u);
    gpio->irq_core = 0;
  }
}

// Busy's set before the callback's read, so one which is being changed is
// either seen as NULL, or waited for
static void _hw_gpio_callback(uint pin, uint32_t events) {
  hw_gpio_t *gpio = pin < NUM_BANK0_GPIOS ? &pins[pin] : NULL;
  if (gpio == NULL) {
    return;
  }
  sys_atomic_set(&gpio->busy, 1);
  hw_gpio_callback_t callback = gpio->callback;
  if (callback == NULL) {
    sys_atomic_set(&gpio->busy, 0);
    return;
  }

  // Set event state
  hw_gpio_event_t event = 0;
  if (events & GPIO_IRQ_EDGE_RISE) {
    event |= hw_gpio_rising;
  }
  if (events & GPIO_IRQ_EDGE_FALL) {
    event |= hw_gpio_falling;
  }

  callback(gpio, event, gpio->userdata);
  sys_atomic_set(&gpio->busy, 0);
}

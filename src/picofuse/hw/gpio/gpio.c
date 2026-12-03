#include "private.h"
#include <picofuse/sys.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

///////////////////////////////////////////////////////////////////////////////
// FORWARD DECLARATIONS

/** @brief A handle only counts as usable while a backend has it bound - see
 * struct hw_gpio_t in private.h. */
static inline bool _hw_gpio_valid(const hw_gpio_t *gpio) {
  return gpio != NULL && gpio->ops != NULL && gpio->context != NULL;
}

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS (see private.h)

void *_hw_gpio_context(const hw_gpio_t *gpio) {
  return gpio != NULL ? gpio->context : NULL;
}

///////////////////////////////////////////////////////////////////////////////
// PUBLIC METHODS
//
// hw_gpio_init()/hw_gpio_count() are platform-specific (see
// linux/gpio.c) - they're the ones that decide which backend (native GPIO,
// FTDI, ...) a given bank/pin uses, and bind a handle of their own to its
// hw_gpio_ops_t and context. Everything below
// just dispatches through whatever hw_gpio_init() handed back, so it works
// unmodified once a real backend exists - it's shared by both host
// platforms rather than duplicated per-platform.

void hw_gpio_deinit(hw_gpio_t *gpio) {
  if (!_hw_gpio_valid(gpio) || gpio->ops->deinit == NULL) {
    return;
  }
  gpio->ops->deinit(gpio); // which unbinds it, as it's the backend's
}

uint8_t hw_gpio_pin(const hw_gpio_t *gpio) {
  if (!_hw_gpio_valid(gpio) || gpio->ops->pin == NULL) {
    return 0;
  }
  return gpio->ops->pin((hw_gpio_t *)gpio);
}

uint8_t hw_gpio_bank(const hw_gpio_t *gpio) {
  if (!_hw_gpio_valid(gpio) || gpio->ops->bank == NULL) {
    return 0;
  }
  return gpio->ops->bank((hw_gpio_t *)gpio);
}

bool hw_gpio_set_callback(hw_gpio_t *gpio, hw_gpio_callback_t callback, void *userdata) {
  if (!_hw_gpio_valid(gpio) || gpio->ops->set_callback == NULL) {
    return false;
  }
  return gpio->ops->set_callback(gpio, callback, userdata);
}

hw_gpio_mode_t hw_gpio_get_mode(const hw_gpio_t *gpio) {
  if (!_hw_gpio_valid(gpio) || gpio->ops->get_mode == NULL) {
    return hw_gpio_none;
  }
  return gpio->ops->get_mode((hw_gpio_t *)gpio);
}

void hw_gpio_set_mode(hw_gpio_t *gpio, hw_gpio_mode_t mode) {
  if (!_hw_gpio_valid(gpio) || gpio->ops->set_mode == NULL) {
    return;
  }
  gpio->ops->set_mode(gpio, mode);
}

bool hw_gpio_get(const hw_gpio_t *gpio) {
  if (!_hw_gpio_valid(gpio) || gpio->ops->get == NULL) {
    return false;
  }
  return gpio->ops->get((hw_gpio_t *)gpio);
}

void hw_gpio_set(hw_gpio_t *gpio, bool value) {
  if (!_hw_gpio_valid(gpio) || gpio->ops->set == NULL) {
    return;
  }
  gpio->ops->set(gpio, value);
}

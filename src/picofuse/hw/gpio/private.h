#pragma once
#include <picofuse/hw/gpio.h>
#include <stdbool.h>
#include <stdint.h>

/**
 * @brief Backend operations for a single GPIO pin.
 *
 * A pin on a host platform isn't a fixed hardware register - it's either
 * the OS's own native GPIO interface or a device sitting behind an FTDI
 * adapter - so each backend (native chardev, FTDI, ...) implements this and
 * sets it in the handle it hands out from `hw_gpio_init()`. Every public
 * `hw_gpio_*` operation (see gpio.c) dispatches through whichever table the
 * handle was constructed with.
 */
typedef struct hw_gpio_ops_t {
  uint8_t (*pin)(hw_gpio_t *gpio);
  uint8_t (*bank)(hw_gpio_t *gpio);
  bool (*get)(hw_gpio_t *gpio);
  void (*set)(hw_gpio_t *gpio, bool value);
  hw_gpio_mode_t (*get_mode)(hw_gpio_t *gpio);
  void (*set_mode)(hw_gpio_t *gpio, hw_gpio_mode_t mode);
  bool (*set_callback)(hw_gpio_t *gpio, hw_gpio_callback_t callback, void *userdata);
  void (*deinit)(hw_gpio_t *gpio);
} hw_gpio_ops_t;

/**
 * @brief A handle: a backend's operations and its private context.
 *
 * A backend keeps each handle in its own storage, such as its static context
 * for the pin, so none is allocated: it sets both when it hands one out from
 * `hw_gpio_init()`, and clears `ops` when it's deinitialized, after which it
 * isn't valid.
 */
struct hw_gpio_t {
  const hw_gpio_ops_t *ops;
  void *context;
};

/**
 * @brief Get a handle's backend-private context.
 * @return Its context, or `NULL` if `gpio` is `NULL`.
 */
void *_hw_gpio_context(const hw_gpio_t *gpio);


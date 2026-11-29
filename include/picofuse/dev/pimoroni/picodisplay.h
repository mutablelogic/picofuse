/**
 * @file picodisplay.h
 * @brief Pimoroni Pico Display Pack: its display, backlight, RGB LED and four
 * buttons.
 * @defgroup PicoDisplay Pico Display Pack
 * @ingroup Display
 *
 * Pimoroni's Pico Display Pack (1.14") on a Pico: a 135x240 ST7789 panel (see
 * @ref ST7789) on SPI0, its backlight, an RGB LED, and buttons A, B, X and Y,
 * at the pack's own pins:
 *
 * | Pin | Use |
 * |---|---|
 * | GP4 | SPI0 MISO, which the pack doesn't use |
 * | GP6, GP7, GP8 | The RGB LED's red, green and blue, lit low |
 * | GP12, GP13, GP14, GP15 | Buttons A, B, X and Y, pressed low |
 * | GP16 | `/DC` |
 * | GP17 | `/CS` |
 * | GP18, GP19 | SPI0 SCK and MOSI |
 * | GP20 | The backlight |
 *
 * @code
 * dev_picodisplay_t *pack = dev_picodisplay_init(90); // landscape, 240x135
 * pix_display_t *display = dev_picodisplay_display(pack);
 * hw_led_set_color(dev_picodisplay_led(pack), 0, PIX_COLOR_GREEN);
 * dev_picodisplay_register_hid(pack, hid, NULL); // KEYCODE_A, _B, _X and _Y
 * @endcode
 */
#pragma once

#include <picofuse/dev/st7789.h>
#include <picofuse/hid.h>
#include <picofuse/hw.h>
#include <picofuse/pix.h>
#include <stdbool.h>
#include <stdint.h>

///////////////////////////////////////////////////////////////////////////////
// CONSTANTS

/**
 * @brief The buttons' pins, in GPIO bank 0.
 * @ingroup PicoDisplay
 */
#define DEV_PICODISPLAY_BUTTON_A 12u
#define DEV_PICODISPLAY_BUTTON_B 13u
#define DEV_PICODISPLAY_BUTTON_X 14u
#define DEV_PICODISPLAY_BUTTON_Y 15u

///////////////////////////////////////////////////////////////////////////////
// TYPES

/**
 * @brief Opaque Pico Display Pack handle.
 * @ingroup PicoDisplay
 */
typedef struct dev_picodisplay_t dev_picodisplay_t;

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

/** @name Lifecycle
 * @{ */

/**
 * @brief Initialize a Pico Display Pack: SPI0, its pins, the panel and its
 * display, with the backlight on and the RGB LED off.
 * @ingroup PicoDisplay
 * @param rotation Degrees clockwise from portrait - 0, 90, 180 or 270. 90 and
 * 270 are landscape, 240x135.
 * @return Pico Display Pack handle, or `NULL` on failure, including another
 * rotation, or pins or SPI0 which are in use already.
 */
dev_picodisplay_t *dev_picodisplay_init(uint16_t rotation);

/**
 * @brief Deinitialize a Pico Display Pack, with its display and LEDs, turning
 * the backlight and RGB LED off. Buttons registered with
 * dev_picodisplay_register_hid() stay the HID instance's. Passing `NULL` is a
 * no-op.
 * @ingroup PicoDisplay
 */
void dev_picodisplay_deinit(dev_picodisplay_t *pack);

/** @} */

///////////////////////////////////////////////////////////////////////////////
// METHODS

/** @name Methods
 * @{ */

/**
 * @brief Return the pack's display, which it owns.
 * @ingroup PicoDisplay
 * @return The display, @ref PIX_FMT_RGB565, as dev_st7789_display(), or `NULL`
 * if @p pack is `NULL`. It's deinitialized with the pack.
 */
pix_display_t *dev_picodisplay_display(dev_picodisplay_t *pack);

/**
 * @brief Return the pack's ST7789.
 * @ingroup PicoDisplay
 */
dev_st7789_t *dev_picodisplay_st7789(dev_picodisplay_t *pack);

/**
 * @brief Return the backlight, a PWM LED which the pack owns, which can be
 * dimmed with hw_led_set_brightness().
 * @ingroup PicoDisplay
 */
hw_led_t *dev_picodisplay_backlight(dev_picodisplay_t *pack);

/**
 * @brief Return the RGB LED, which the pack owns (see hw_led_init_rgb()).
 * @ingroup PicoDisplay
 */
hw_led_t *dev_picodisplay_led(dev_picodisplay_t *pack);

/**
 * @brief Register the pack's buttons A, B, X and Y as HID inputs.
 * @ingroup PicoDisplay
 * @param pack Pico Display Pack handle.
 * @param instance HID instance, which owns the buttons from then on, and
 * deregisters them with hid_deregister() or hid_deinit().
 * @param userdata Opaque user data for each, retrievable via
 * hid_device_userdata().
 * @return `true` if all four are registered, or `false`, with none of them
 * registered.
 *
 * A press reports @ref KEYCODE_A, @ref KEYCODE_B, @ref KEYCODE_X or @ref
 * KEYCODE_Y with `hid_state_on`, and a release the same with `hid_state_off`.
 * Each is its own HID device, as hid_register_gpio_pullup() registers with
 * `invert` set, named "gpio-input", whose id is its pin.
 */
bool dev_picodisplay_register_hid(dev_picodisplay_t *pack, hid_t *instance, void *userdata);

/** @} */

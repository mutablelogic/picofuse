/**
 * @file inkypack.h
 * @brief Pimoroni Pico Inky Pack: its e-ink display and three buttons.
 * @defgroup InkyPack Inky Pack
 * @ingroup UC8151
 *
 * Pimoroni's Pico Inky Pack on a Pico: a 296x128 UC8151 e-ink panel (see
 * @ref UC8151) on SPI0, and buttons A, B and C, at the pack's own pins. The
 * panel's config sets its speed and partial refreshes, so a press can be shown
 * in under a second:
 *
 * | Pin | Use |
 * |---|---|
 * | GP12, GP13, GP14 | Buttons A, B and C, pressed low |
 * | GP16 | SPI0 MISO, which the pack doesn't use |
 * | GP17 | `/CS` |
 * | GP18, GP19 | SPI0 SCK and MOSI |
 * | GP20 | `/DC` |
 * | GP21 | `/RESET` |
 * | GP26 | `BUSY` |
 *
 * @code
 * // The fast speed, with partial refreshes of what's redrawn, and a full one
 * // after every eighth
 * dev_uc8151_config_t config = {.speed = dev_uc8151_speed_fast, .partial = 8};
 * dev_inkypack_t *inky = dev_inkypack_init(&config);
 * pix_display_t *display = dev_inkypack_display(inky);
 * dev_inkypack_register_hid(inky, hid, NULL); // KEYCODE_A, _B and _C
 * @endcode
 */
#pragma once

#include <picofuse/dev/uc8151.h>
#include <picofuse/hid.h>
#include <picofuse/pix.h>
#include <stdbool.h>

///////////////////////////////////////////////////////////////////////////////
// CONSTANTS

/**
 * @brief The buttons' pins, in GPIO bank 0.
 * @ingroup InkyPack
 */
#define DEV_INKYPACK_BUTTON_A 12u
#define DEV_INKYPACK_BUTTON_B 13u
#define DEV_INKYPACK_BUTTON_C 14u

///////////////////////////////////////////////////////////////////////////////
// TYPES

/**
 * @brief Opaque Inky Pack handle.
 * @ingroup InkyPack
 */
typedef struct dev_inkypack_t dev_inkypack_t;

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

/** @name Lifecycle
 * @{ */

/**
 * @brief Initialize an Inky Pack: SPI0, its pins, the panel and its display.
 * @ingroup InkyPack
 * @param config The panel's rotation, speed and partial refreshes, or `NULL`
 * for the defaults (see dev_uc8151_init()).
 * @return Inky Pack handle, or `NULL` on failure, including pins or SPI0
 * which are in use already. The panel doesn't have to be attached: its `BUSY`
 * pin is pulled up, so it seems ready.
 */
dev_inkypack_t *dev_inkypack_init(const dev_uc8151_config_t *config);

/**
 * @brief Deinitialize an Inky Pack, with its display, once the panel isn't
 * busy. The picture stays, and buttons registered with
 * dev_inkypack_register_hid() stay the HID instance's. Passing `NULL` is a
 * no-op.
 * @ingroup InkyPack
 */
void dev_inkypack_deinit(dev_inkypack_t *inky);

/** @} */

///////////////////////////////////////////////////////////////////////////////
// METHODS

/** @name Methods
 * @{ */

/**
 * @brief Return the pack's display, which it owns.
 * @ingroup InkyPack
 * @return A 296x128 display, @ref PIX_FMT_MONO, as dev_uc8151_display(), or
 * `NULL` if @p inky is `NULL`. It's deinitialized with the pack, so isn't
 * deinitialized by the caller.
 */
pix_display_t *dev_inkypack_display(dev_inkypack_t *inky);

/**
 * @brief Return the pack's UC8151, such as to check whether it's busy.
 * @ingroup InkyPack
 */
dev_uc8151_t *dev_inkypack_uc8151(dev_inkypack_t *inky);

/**
 * @brief Register the pack's buttons A, B and C as HID inputs.
 * @ingroup InkyPack
 * @param inky Inky Pack handle.
 * @param instance HID instance, which owns the buttons from then on, and
 * deregisters them with hid_deregister() or hid_deinit().
 * @param userdata Opaque user data for each, retrievable via
 * hid_device_userdata().
 * @return `true` if all three are registered, or `false`, with none of them
 * registered.
 *
 * A press reports @ref KEYCODE_A, @ref KEYCODE_B or @ref KEYCODE_C with
 * `hid_state_on`, and a release the same with `hid_state_off`. A button held
 * for half a second is pressed again every 100ms, with `hid_state_repeat` too.
 * Each is its own HID device, of class hid_class_joystick, as
 * hid_register_gpio() registers pulled up and inverted, named "gpio-input",
 * whose id is its pin.
 */
bool dev_inkypack_register_hid(dev_inkypack_t *inky, hid_t *instance, void *userdata);

/** @} */

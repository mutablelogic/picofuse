/**
 * @file hw/init.h
 * @ingroup Hardware
 * @brief Hardware initialization, cleanup and polling hooks.
 */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/** @name Lifecycle
 * @{ */

/**
 * @brief Initializes the hardware system on startup.
 * @ingroup Hardware
 */
void hw_init(void);

/**
 * @brief Cleans up the hardware system on shutdown.
 * @ingroup Hardware
 */
void hw_exit(void);

/**
 * @brief Occasional polling function for the hardware system.
 * @ingroup Hardware
 *
 * Call it from any worker, or from several at once. Each part is polled by
 * one at a time: on a Pico, Wi-Fi by whichever worker gets to it first, and
 * USB only on the core which called hw_usb_init(). LEDs and block devices,
 * such as an SD card, are polled from any of them. The watchdog's fed only on
 * the main worker (see sys_runloop_main()), so a board whose main worker's
 * stuck is still reset.
 */
void hw_poll(void);

/** @} */

#ifdef __cplusplus
}
#endif

#include <hardware/adc.h>
#include <picofuse/hw/init.h>
#include <picofuse/sys.h>

#if PICO_CYW43_SUPPORTED
#include <pico/cyw43_arch.h>
#endif

#ifdef PICOFUSE_WIFI
// Defined in wifi.c.
extern void _hw_wifi_poll(void);
#endif

#ifdef PICOFUSE_USB
// Defined in usb.c.
extern void _hw_usb_poll(void);
#endif

// Defined in adc.c.
extern void _hw_adc_module_init(void);

// Defined in flash.c.
extern void _hw_flash_module_init(void);
extern void _hw_flash_module_exit(void);

// Defined in ../led/blink.c.
extern void _hw_led_poll(void);

// Defined in ../block/block.c.
extern void _hw_block_poll(void);

// Defined in watchdog.c.
extern void _hw_watchdog_module_exit(void);
extern void _hw_watchdog_poll(void);

#if (PICO_CYW43_SUPPORTED && PICO_CYW43_ARCH_POLL) || defined(PICOFUSE_WIFI)
// Held by the worker polling Wi-Fi, which the others skip
static sys_atomic_t _hw_poll_wifi;
#endif

///////////////////////////////////////////////////////////////////////////////
// PUBLIC METHODS

/**
 * @brief Initializes the hardware system on startup.
 */
void hw_init(void) {
  adc_init();
  _hw_adc_module_init();
  _hw_flash_module_init();

#if PICO_CYW43_SUPPORTED
  if (cyw43_arch_init()) {
    sys_panicf("cyw43_arch_init failed");
  }
#endif
}

/**
 * @brief Cleans up the hardware system on shutdown.
 */
void hw_exit(void) {
  _hw_watchdog_module_exit();
  _hw_flash_module_exit();
#if PICO_CYW43_SUPPORTED
  cyw43_arch_deinit();
#endif
}

/**
 * @brief Occasional polling function for the hardware system: from any worker
 * (see hw/init.h).
 */
void hw_poll(void) {
#if (PICO_CYW43_SUPPORTED && PICO_CYW43_ARCH_POLL) || defined(PICOFUSE_WIFI)
  // Wi-Fi's polled by one worker at a time, and skipped by the others
  uint32_t idle = 0u;
  if (sys_atomic_compare_swap(&_hw_poll_wifi, &idle, 1u)) {
#if PICO_CYW43_SUPPORTED && PICO_CYW43_ARCH_POLL
    // Only meaningful under the poll architecture - under
    // threadsafe_background, driver/lwIP work already happens on its own via
    // interrupt, and cyw43_arch_poll() isn't there to call.
    cyw43_arch_poll();
#endif
#ifdef PICOFUSE_WIFI
    _hw_wifi_poll();
#endif
    sys_atomic_set(&_hw_poll_wifi, 0u);
  }
#endif
#ifdef PICOFUSE_USB
  _hw_usb_poll();
#endif
  _hw_led_poll();
  _hw_watchdog_poll();
  _hw_block_poll();
}

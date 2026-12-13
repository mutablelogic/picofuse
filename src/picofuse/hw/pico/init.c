#include <hardware/adc.h>
#include <picofuse/hw/init.h>
#include <picofuse/sys.h>

#if PICO_CYW43_SUPPORTED
#include <lwip/netif.h>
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

#if PICO_CYW43_SUPPORTED
///////////////////////////////////////////////////////////////////////////////
// LOOPBACK

// Each interface's loopback queue is delivered in lwIP's context, as cyw43's
// async context runs a worker which is pending
static void _hw_lwip_loopback_work(async_context_t *context,
                                   async_when_pending_worker_t *worker) {
  (void)context;
  (void)worker;
  struct netif *netif;
  NETIF_FOREACH(netif) { netif_poll(netif); }
}

static async_when_pending_worker_t _hw_lwip_loopback_worker = {
    .do_work = _hw_lwip_loopback_work,
};

// lwIP's request, with a packet queued, for netif_poll(): see lwipopts.h. In
// lwIP's context, so the worker's added already. Returns 0, ERR_OK.
int _hw_lwip_poll_loopback(tcpip_callback_fn function, void *ctx) {
  (void)function;
  (void)ctx;
  async_context_set_work_pending(cyw43_arch_async_context(),
                                 &_hw_lwip_loopback_worker);
  return 0;
}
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
  if (!async_context_add_when_pending_worker(cyw43_arch_async_context(),
                                             &_hw_lwip_loopback_worker)) {
    sys_panicf("hw_init: no loopback worker");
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
  async_context_remove_when_pending_worker(cyw43_arch_async_context(),
                                           &_hw_lwip_loopback_worker);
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

#include <picofuse/hw/init.h>

// Defined in ../led/blink.c.
extern void _hw_led_poll(void);

// Defined in ../block/block.c.
extern void _hw_block_poll(void);

// Defined in ../stub/watchdog.c.
extern void _hw_watchdog_module_exit(void);
extern void _hw_watchdog_poll(void);

///////////////////////////////////////////////////////////////////////////////
// PUBLIC METHODS

void hw_init(void) {}

void hw_exit(void) {
  _hw_watchdog_module_exit();
}

void hw_poll(void) {
  _hw_led_poll();
  _hw_watchdog_poll();
  _hw_block_poll();
}

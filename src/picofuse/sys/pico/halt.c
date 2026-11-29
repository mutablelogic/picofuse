#include <picofuse/sys.h>

// Defined in stdio_usb.c
extern void _sys_stdio_usb_flush(void);

// Interrupts are left as they are, so with standard output over USB, TinyUSB keeps
// running and the port stays, once what's been written is sent
_Noreturn void sys_halt(void) {
  _sys_stdio_usb_flush();
  for (;;) {
  }
}

// Returning from main() halts too, rather than with the SDK's breakpoint, which
// faults without a debugger, and so stops USB before what's written is sent
_Noreturn void _exit(int status) {
  (void)status;
  sys_halt();
}

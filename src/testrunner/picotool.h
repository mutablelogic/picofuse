#pragma once
#include <stdbool.h>
#include <stdint.h>

// Options for running a test over USB alone, with no debug probe
typedef struct {
  const char *picotool; // path to the picotool binary
  const char *elf;      // path to the .elf to load and run
  uint32_t timeout;     // seconds for the test, once it's loaded, or 0 for no limit
  bool verbose;         // pass picotool's own output through
  const char *serial;   // the board's USB serial port, or NULL/"" to find it
} exec_picotool_opts_t;

// Loads opts->elf onto a board over USB with picotool, runs it, and reads the
// test's markers from the board's USB serial port, as a test built with
// TEST_STDIO sys_stdio_usb writes them. The board's put into BOOTSEL first, by
// picotool through the USB reset interface of the program it's running, or by
// its buttons, which it waits for. Without opts->serial, the port is the one
// which appears once the test runs. If the board resets, the port's opened
// again when it's back. Returns false on a picotool failure, a "[PANIC] "
// line, or the timeout.
bool exec_picotool(const exec_picotool_opts_t *opts);

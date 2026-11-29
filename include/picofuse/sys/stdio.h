/**
 * @file stdio.h
 * @brief Standard input and output streams.
 */
#pragma once
#include "io.h"

#ifdef __cplusplus
extern "C" {
#endif

///////////////////////////////////////////////////////////////////////////////
// TYPES

/**
 * @brief Standard input/output backend types.
 * @ingroup System
 * @headerfile stdio.h picofuse/sys.h
 */
typedef enum sys_stdio_t {
  /** @brief No standard input/output backend. */
  sys_stdio_none = 0,
  /** @brief UART standard input/output backend: on a Pico, the board's
   * default UART, which is the default, or SEGGER RTT on a board which has no
   * UART, such as a Pimoroni Presto. */
  sys_stdio_uart,
  /** @brief USB standard input/output backend: on a Pico, a CDC serial port,
   * unless it's built with PICOFUSE_USB, which has the USB controller for a
   * host, or without PICOFUSE_STDIO_USB, when it's the UART. Starting waits
   * for a terminal to open the port, for up to
   * PICOFUSE_STDIO_USB_CONNECT_TIMEOUT_MS (5s by default, set when picofuse is
   * built), and output is dropped while nothing has it open. sys_halt() sends
   * what's been written before it halts. */
  sys_stdio_usb,
  /** @brief SEGGER RTT standard input/output backend, through a debug probe.
   * Output waits for the probe to read it when its buffer's full, but once
   * nothing's been read for 500 ms, such as without a probe, what doesn't fit
   * is dropped, until the probe reads again. */
  sys_stdio_rtt,
} sys_stdio_t;

///////////////////////////////////////////////////////////////////////////////
// GLOBALS

/**
 * @brief Standard output stream.
 * @ingroup System
 *
 * Set by sys_init(), or NULL if no output stream is available.
 */
extern sys_iostream_t *sys_stdout;

/**
 * @brief Standard input stream.
 * @ingroup System
 *
 * Set by sys_init(), or NULL if no input stream is available.
 */
extern sys_iostream_t *sys_stdin;

#ifdef __cplusplus
}
#endif
#include <picofuse/sys.h>

#include "../iostream/iostream.h"
#include <SEGGER_RTT.h>

// How long the output buffer can stay full, with nothing read from it, before
// it's taken that nothing's reading, such as when there's no debug probe
#ifndef SYS_STDIO_RTT_STALL_MS
#define SYS_STDIO_RTT_STALL_MS 500
#endif

// Whether output's being dropped, as nothing's reading it, and since when the
// buffer's been full, and where the debug probe had read to then
static bool _sys_stdio_rtt_dropping = false;
static bool _sys_stdio_rtt_stalled = false;
static uint64_t _sys_stdio_rtt_stalled_ms = 0;
static unsigned _sys_stdio_rtt_read_off = 0;

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

static size_t _sys_stdio_rtt_read(sys_iostream_t *stream, char *buf, size_t n) {
  (void)stream;
  return SEGGER_RTT_Read(0, buf, (unsigned)n);
}

// What fits in the output buffer. If it's full, callers retry for what didn't
// fit while a debug probe is reading it, but once it's stayed full, with
// nothing read, for SYS_STDIO_RTT_STALL_MS, nothing's reading, and what doesn't
// fit is dropped, so output doesn't stall, until the probe reads again.
static size_t _sys_stdio_rtt_write(sys_iostream_t *stream, const char *buf,
                                   size_t n) {
  (void)stream;
  size_t written = SEGGER_RTT_Write(0, buf, (unsigned)n);
  unsigned read_off = _SEGGER_RTT.aUp[0].RdOff;
  if (read_off != _sys_stdio_rtt_read_off) {
    _sys_stdio_rtt_read_off = read_off; // the probe's reading
    _sys_stdio_rtt_stalled = false;
    _sys_stdio_rtt_dropping = false;
  }
  if (written == n || _sys_stdio_rtt_dropping) {
    return n;
  }
  uint64_t now = sys_timestamp_ms();
  if (!_sys_stdio_rtt_stalled) {
    _sys_stdio_rtt_stalled = true;
    _sys_stdio_rtt_stalled_ms = now;
  } else if (now - _sys_stdio_rtt_stalled_ms >= SYS_STDIO_RTT_STALL_MS) {
    _sys_stdio_rtt_dropping = true;
    return n;
  }
  return written;
}

static ptrdiff_t _sys_stdio_rtt_seek(sys_iostream_t *stream, ptrdiff_t offset,
                                     bool abs) {
  (void)stream;
  (void)offset;
  (void)abs;
  return -1;
}

///////////////////////////////////////////////////////////////////////////////
// GLOBALS

static const sys_iostream_ops_t _sys_stdio_rtt_ops = {
    .read = _sys_stdio_rtt_read,
    .write = _sys_stdio_rtt_write,
    .seek = _sys_stdio_rtt_seek,
    .set_callback = NULL,
    .close = NULL,
};

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

static sys_iostream_t *_sys_stdio_rtt_open(void) {
  return _sys_iostream_alloc(&_sys_stdio_rtt_ops);
}

///////////////////////////////////////////////////////////////////////////////
// MODULE LIFECYCLE

void _sys_stdio_rtt_init(void) {
  SEGGER_RTT_Init();
  SEGGER_RTT_SetFlagsUpBuffer(0, SEGGER_RTT_MODE_NO_BLOCK_TRIM);
  sys_stdout = _sys_stdio_rtt_open();
  sys_stdin = sys_stdout;
  sys_assert(sys_stdout != NULL);
}

void _sys_stdio_rtt_exit(void) {
  sys_iostream_close(sys_stdout);
  sys_stdout = NULL;
  sys_stdin = NULL;
}
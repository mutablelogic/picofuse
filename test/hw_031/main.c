#define _GNU_SOURCE
#include <fcntl.h>
#include <picofuse/hw.h>
#include <picofuse/sys.h>
#include <stdlib.h>
#include <test/test.h>
#include <unistd.h>

// A callback set on a host UART is told about bytes which arrived before it was set,
// with a pseudo-terminal as the serial device
static int calls = 0;
static sys_iostream_event_t seen = sys_iostream_event_none;

static void on_ready(sys_iostream_t *stream, sys_iostream_event_t events,
                     void *userdata) {
  (void)stream;
  (void)userdata;
  calls++;
  seen |= events;
}

test_main_hw(0) {
  int master = posix_openpt(O_RDWR | O_NOCTTY);
  test_assert(master >= 0);
  test_assert(grantpt(master) == 0);
  test_assert(unlockpt(master) == 0);
  const char *path = ptsname(master);
  test_assert(path != NULL);

  sys_iostream_t *uart = hw_uart_init_device(path, 115200, NULL);
  test_assert(uart != NULL);

  // No bytes, so setting the callback doesn't call it
  test_assert(sys_iostream_set_callback(uart, on_ready, NULL) == true);
  test_assert(calls == 0);
  test_assert(sys_iostream_set_callback(uart, NULL, NULL) == true);

  // Bytes arrive with no callback, and the receiving thread buffers them
  test_assert(write(master, "hi", 2) == 2);
  sys_sleep_ms(200);

  // Setting the callback reports them
  test_assert(sys_iostream_set_callback(uart, on_ready, NULL) == true);
  test_assert(calls == 1);
  test_assert((seen & sys_iostream_event_read) != 0);
  test_assert(sys_iostream_set_callback(uart, NULL, NULL) == true);

  char buf[4];
  test_assert(sys_iostream_read(uart, buf, sizeof(buf)) == 2);
  test_assert(buf[0] == 'h' && buf[1] == 'i');

  // Once they're read, there's nothing to report
  test_assert(sys_iostream_set_callback(uart, on_ready, NULL) == true);
  test_assert(calls == 1);

  sys_iostream_close(uart);
  close(master);
}

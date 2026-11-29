#define _GNU_SOURCE
#include <fcntl.h>
#include <picofuse/hw.h>
#include <picofuse/sys.h>
#include <stdlib.h>
#include <test/test.h>
#include <unistd.h>

// A callback set on a host UART is told about bytes which arrived before it was set,
// including one which was peeked at, with a pseudo-terminal as the serial device
static sys_atomic_t calls;
static sys_atomic_t seen;

static void on_ready(sys_iostream_t *stream, sys_iostream_event_t events,
                     void *userdata) {
  (void)stream;
  (void)userdata;
  sys_atomic_inc(&calls);
  sys_atomic_set(&seen, sys_atomic_get(&seen) | (uint32_t)events);
}

test_main_hw(0) {
  sys_atomic_init(&calls, 0);
  sys_atomic_init(&seen, sys_iostream_event_none);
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
  test_assert(sys_atomic_get(&calls) == 0);
  test_assert(sys_iostream_set_callback(uart, NULL, NULL) == true);

  // A byte arrives with no callback. It's one, so the receiving thread takes it in one
  // read, and peeking waits until it has, leaving it to be read.
  test_assert(write(master, "h", 1) == 1);
  int peeked = SYS_IOSTREAM_EOF;
  for (int i = 0; i < 200 && peeked == SYS_IOSTREAM_EOF; i++) {
    peeked = sys_iostream_peek(uart);
    if (peeked == SYS_IOSTREAM_EOF) {
      sys_sleep_ms(10);
    }
  }
  test_assert(peeked == 'h');

  // Setting the callback reports it, before it returns
  test_assert(sys_iostream_set_callback(uart, on_ready, NULL) == true);
  test_assert(sys_atomic_get(&calls) == 1);
  test_assert((sys_atomic_get(&seen) & sys_iostream_event_read) != 0);
  test_assert(sys_iostream_set_callback(uart, NULL, NULL) == true);

  char buf[4];
  test_assert(sys_iostream_read(uart, buf, sizeof(buf)) == 1);
  test_assert(buf[0] == 'h');

  // Once it's read, there's nothing to report
  test_assert(sys_iostream_set_callback(uart, on_ready, NULL) == true);
  test_assert(sys_atomic_get(&calls) == 1);

  sys_iostream_close(uart);
  close(master);
}

#define _GNU_SOURCE
#include <fcntl.h>
#include <picofuse/hw.h>
#include <picofuse/sys.h>
#include <stdlib.h>
#include <string.h>
#include <test/test.h>
#include <unistd.h>

// A callback set on a host UART is told about bytes which arrived before it was set,
// including one which was peeked at, with a pseudo-terminal as the serial device. Then
// bytes in the device before a callback which reads them is set, which the watcher
// tells it about on its own thread, and more while it's set, each time they arrive.
static sys_atomic_t calls;
static sys_atomic_t seen;

static void on_ready(sys_iostream_t *stream, sys_iostream_event_t events,
                     void *userdata) {
  (void)stream;
  (void)userdata;
  sys_atomic_inc(&calls);
  sys_atomic_set(&seen, sys_atomic_get(&seen) | (uint32_t)events);
}

// Reads all that's waiting, as it isn't told again about what's left. Only this
// thread changes the count, whose setting releases what was read.
static sys_atomic_t drains;
static char drained[16];
static size_t drained_length = 0;

static void on_drain(sys_iostream_t *stream, sys_iostream_event_t events,
                     void *userdata) {
  (void)events;
  (void)userdata;
  size_t n;
  while (drained_length < sizeof(drained) - 1 &&
         (n = sys_iostream_read(stream, drained + drained_length,
                                sizeof(drained) - 1 - drained_length)) > 0) {
    drained_length += n;
  }
  sys_atomic_set(&drains, sys_atomic_get(&drains) + 1);
}

static bool wait_for_drains(uint32_t count) {
  for (int i = 0; i < 200 && sys_atomic_get(&drains) < count; i++) {
    sys_sleep_ms(5);
  }
  return sys_atomic_get(&drains) >= count;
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

  // A byte arrives with no callback, which peeking finds once it's arrived, leaving it to
  // be read. It's the stream's now, not the device's.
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
  test_assert(sys_iostream_set_callback(uart, NULL, NULL) == true);

  // Bytes left in the device before a callback's set, which the watcher tells it about,
  // on its own thread, and it reads all of them
  sys_atomic_init(&drains, 0);
  test_assert(write(master, "abc", 3) == 3);
  sys_sleep_ms(20);
  test_assert(sys_iostream_set_callback(uart, on_drain, NULL) == true);
  test_assert(wait_for_drains(1));
  test_assert(drained_length == 3 && memcmp(drained, "abc", 3) == 0);

  // And more while it's set, which is another call
  test_assert(write(master, "de", 2) == 2);
  test_assert(wait_for_drains(2));
  test_assert(drained_length == 5 && memcmp(drained, "abcde", 5) == 0);
  test_assert(sys_iostream_set_callback(uart, NULL, NULL) == true);

  sys_iostream_close(uart);
  close(master);
}

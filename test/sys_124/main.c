#include <picofuse/sys.h>
#include <string.h>
#include <test/test.h>
#if !defined(SYSTEM_NAME_PICO)
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

// sys_file_open() and readiness callbacks on a named pipe, on a Mac or Linux: the
// callback isn't called before anything's written, is called once it is, on the
// watcher's thread, where it reads all of it, and isn't called once it's removed. A
// stream opened only for writing has no readiness. On a Pico there are no files.

#if !defined(SYSTEM_NAME_PICO)
static sys_atomic_t _calls = {0};
static char _got[16];
static size_t _length = 0;

static void _ready(sys_iostream_t *stream, sys_iostream_event_t events, void *userdata) {
  test_assert(events == sys_iostream_event_read && userdata == &_calls);
  size_t n;
  while (_length < sizeof(_got) - 1 &&
         (n = sys_iostream_read(stream, _got + _length, sizeof(_got) - 1 - _length)) > 0) {
    _length += n;
  }
  sys_atomic_inc(&_calls);
}

static bool _wait(uint32_t calls) {
  uint64_t start = sys_timestamp_ms();
  while (sys_atomic_get(&_calls) < calls && sys_timestamp_ms() - start < 1000) {
    sys_sleep_ms(1);
  }
  return sys_atomic_get(&_calls) >= calls;
}
#endif

test_main_sys(0) {
  test_assert(sys_file_open(NULL, sys_file_read) == NULL);
#if defined(SYSTEM_NAME_PICO)
  test_assert(sys_file_open("/dev/null", sys_file_read) == NULL);
#else
  test_assert(sys_file_open("/nothing/here", sys_file_read) == NULL);
  test_assert(sys_file_open("/dev/null", (sys_file_mode_t)7) == NULL);

  // A pipe, with each end a stream
  char path[64];
  snprintf(path, sizeof(path), "/tmp/picofuse_sys_124_%d", (int)getpid());
  unlink(path);
  test_assert(mkfifo(path, 0600) == 0);
  sys_iostream_t *reader = sys_file_open(path, sys_file_read);
  sys_iostream_t *writer = sys_file_open(path, sys_file_write);
  test_assert(reader != NULL && writer != NULL);
  test_assert(!sys_iostream_set_callback(writer, _ready, NULL)); // no readiness
  test_assert(sys_iostream_read(reader, _got, sizeof(_got)) == 0); // and it doesn't block

  // Nothing's written, so it isn't called, then it is, and reads it all
  test_assert(sys_iostream_set_callback(reader, _ready, &_calls));
  sys_sleep_ms(50);
  test_assert(sys_atomic_get(&_calls) == 0);
  test_assert(sys_iostream_write(writer, "hello", 5) == 5);
  test_assert(_wait(1));
  test_assert(_length == 5 && memcmp(_got, "hello", 5) == 0);

  // More, which is another call
  test_assert(sys_iostream_write(writer, " you", 4) == 4);
  test_assert(_wait(2));
  test_assert(_length == 9 && memcmp(_got, "hello you", 9) == 0);

  // Removed, it isn't called again
  test_assert(sys_iostream_set_callback(reader, NULL, NULL));
  uint32_t calls = sys_atomic_get(&_calls);
  test_assert(sys_iostream_write(writer, "!", 1) == 1);
  sys_sleep_ms(50);
  test_assert(sys_atomic_get(&_calls) == calls);

  // And again, which reads what's waiting once more arrives
  test_assert(sys_iostream_set_callback(reader, _ready, &_calls));
  test_assert(sys_iostream_write(writer, "?", 1) == 1);
  test_assert(_wait(calls + 1));
  test_assert(_length == 11 && memcmp(_got, "hello you!?", 11) == 0);

  sys_iostream_close(writer);
  sys_iostream_close(reader); // which removes its callback
  unlink(path);
#endif
}

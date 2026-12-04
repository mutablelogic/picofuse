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
// watcher's thread, where it reads all of it, and isn't called once it's removed,
// and removing it waits for it, if it's running, even if it removed itself. A
// stream opened only for writing has no readiness. And a file made, appended to
// and emptied. On a Pico there are no files.

#if !defined(SYSTEM_NAME_PICO)
static sys_atomic_t _calls = {0};
static char _got[16];
static size_t _length = 0;

static void _ready(sys_iostream_t *stream, sys_iostream_mode_t events, void *userdata) {
  test_assert(events == sys_iostream_event_read && userdata == &_calls);
  size_t n;
  while (_length < sizeof(_got) - 1 &&
         (n = sys_iostream_read(stream, _got + _length, sizeof(_got) - 1 - _length)) > 0) {
    _length += n;
  }
  // Only this thread changes it, and setting it releases what was read
  sys_atomic_set(&_calls, sys_atomic_get(&_calls) + 1);
}

// Removes itself, then is slow, so a remover elsewhere has to wait for it
static sys_atomic_t _running = {0};
static void _slow(sys_iostream_t *stream, sys_iostream_mode_t events, void *userdata) {
  (void)events;
  (void)userdata;
  sys_atomic_set(&_running, 1);
  test_assert(sys_iostream_set_callback(stream, NULL, NULL)); // doesn't wait for itself
  char discarded[16];
  while (sys_iostream_read(stream, discarded, sizeof(discarded)) > 0) {
  }
  sys_sleep_ms(100);
  sys_atomic_set(&_running, 0);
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
  test_assert(sys_file_open(NULL, sys_iostream_event_read) == NULL);
#if defined(SYSTEM_NAME_PICO)
  test_assert(sys_file_open("/dev/null", sys_iostream_event_read) == NULL);
#else
  test_assert(sys_file_open("/nothing/here", sys_iostream_event_read) == NULL);
  test_assert(sys_file_open("/dev/null", sys_iostream_event_none) == NULL);

  // A pipe, with each end a stream
  char path[64];
  snprintf(path, sizeof(path), "/tmp/picofuse_sys_124_%d", (int)getpid());
  unlink(path);
  test_assert(mkfifo(path, 0600) == 0);
  sys_iostream_t *reader = sys_file_open(path, sys_iostream_event_read);
  sys_iostream_t *writer = sys_file_open(path, sys_iostream_event_write);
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

  // And again, which is called for what's waiting already, and then for more
  test_assert(sys_iostream_set_callback(reader, _ready, &_calls));
  test_assert(_wait(calls + 1));
  test_assert(_length == 10 && memcmp(_got, "hello you!", 10) == 0);
  test_assert(sys_iostream_write(writer, "?", 1) == 1);
  test_assert(_wait(calls + 2));
  test_assert(_length == 11 && memcmp(_got, "hello you!?", 11) == 0);

  // A callback which removes itself, and is still running when it's removed from
  // here too, which waits for it
  test_assert(sys_iostream_set_callback(reader, _slow, NULL));
  test_assert(sys_iostream_write(writer, "x", 1) == 1);
  uint64_t start = sys_timestamp_ms();
  while (sys_atomic_get(&_running) == 0 && sys_timestamp_ms() - start < 1000) {
    sys_sleep_ms(1);
  }
  test_assert(sys_atomic_get(&_running) == 1);
  test_assert(sys_iostream_set_callback(reader, NULL, NULL));
  test_assert(sys_atomic_get(&_running) == 0);

  sys_iostream_close(writer);
  sys_iostream_close(reader); // which removes its callback
  unlink(path);

  // A file: made, emptied and appended to, which need writing
  snprintf(path, sizeof(path), "/tmp/picofuse_sys_124_%d.txt", (int)getpid());
  unlink(path);
  const sys_iostream_mode_t made = sys_iostream_event_write | sys_iostream_event_create;
  test_assert(sys_file_open(path, sys_iostream_event_write) == NULL);
  test_assert(sys_file_open(path, sys_iostream_event_read | sys_iostream_event_create) == NULL);
  test_assert(sys_file_open(path, (sys_iostream_mode_t)(made | 32u)) == NULL);
  writer = sys_file_open(path, made);
  test_assert(writer != NULL && sys_iostream_write(writer, "hello", 5) == 5);
  sys_iostream_close(writer);
  writer = sys_file_open(path, made | sys_iostream_event_append);
  test_assert(writer != NULL && sys_iostream_seek(writer, 0, true) == 0);
  test_assert(sys_iostream_write(writer, "!", 1) == 1);
  sys_iostream_close(writer);
  char buf[16] = {0};
  reader = sys_file_open(path, sys_iostream_event_read);
  test_assert(reader != NULL && sys_iostream_read(reader, buf, sizeof(buf)) == 6);
  test_assert(memcmp(buf, "hello!", 6) == 0);
  sys_iostream_close(reader);
  writer = sys_file_open(path, sys_iostream_event_write | sys_iostream_event_truncate);
  test_assert(writer != NULL);
  sys_iostream_close(writer);
  reader = sys_file_open(path, sys_iostream_event_read);
  test_assert(reader != NULL && sys_iostream_read(reader, buf, sizeof(buf)) == 0);
  sys_iostream_close(reader);
  unlink(path);
#endif
}

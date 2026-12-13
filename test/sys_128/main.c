#include <picofuse/sys.h>
#include <test/test.h>

// sys_iostream_set_close_callback(): called once, as a stream's closed, with its user
// data; the last one set; and not for the next stream in the same slot

static int _closed[2];

static void _on_close(void *user) {
  _closed[(int *)user - _closed]++;
}

test_main_sys(0) {
  char buf[16];
  test_assert(!sys_iostream_set_close_callback(NULL, _on_close, NULL));

  // Called once it's closed, with its user data, and only the last one set
  sys_iostream_t *s = sys_string_open(buf, sizeof(buf));
  test_assert(s != NULL);
  test_assert(sys_iostream_set_close_callback(s, _on_close, &_closed[0]));
  test_assert(sys_iostream_set_close_callback(s, _on_close, &_closed[1]));
  test_assert(_closed[0] == 0 && _closed[1] == 0);
  sys_iostream_close(s);
  test_assert(_closed[0] == 0 && _closed[1] == 1);

  // Removed with NULL
  s = sys_string_open(buf, sizeof(buf));
  test_assert(s != NULL);
  test_assert(sys_iostream_set_close_callback(s, _on_close, &_closed[0]));
  test_assert(sys_iostream_set_close_callback(s, NULL, NULL));
  sys_iostream_close(s);
  test_assert(_closed[0] == 0 && _closed[1] == 1);

  // A stream in the slot a closed one had doesn't call it
  s = sys_string_open(buf, sizeof(buf));
  test_assert(s != NULL);
  test_assert(sys_iostream_set_close_callback(s, _on_close, &_closed[0]));
  sys_iostream_close(s);
  test_assert(_closed[0] == 1);
  s = sys_string_open(buf, sizeof(buf));
  test_assert(s != NULL);
  sys_iostream_close(s);
  test_assert(_closed[0] == 1 && _closed[1] == 1);
}

#pragma once
#include <picofuse/sys/io.h>
#include <stdbool.h>
#include <stddef.h>

///////////////////////////////////////////////////////////////////////////////
// TYPES

// A stream's behaviour is dispatched through this vtable - each backend
// implements plain sequential read/write, and seek(s, offset, abs) to
// move its position. For a backend with a stable addressable source (a
// string), seeking is just moving a cursor - nothing to buffer. A
// backend without one (a real file stream, say) would need to buffer
// recently-read bytes itself to support seeking backward; that's
// entirely its own concern, invisible here.
// sys_iostream_peek() (iostream.c) is generic - built once on top of
// read+seek - so backends never implement peeking directly.
typedef struct sys_iostream_ops_t {
  size_t (*read)(sys_iostream_t *s, char *buf, size_t n);
  size_t (*write)(sys_iostream_t *s, const char *buf, size_t n);
  ptrdiff_t (*seek)(sys_iostream_t *s, ptrdiff_t offset, bool abs);
  bool (*set_callback)(sys_iostream_t *s, sys_iostream_callback_t callback,
                       void *userdata);
  void (*close)(sys_iostream_t *s); // optional, NULL if nothing to release
  // optional, NULL if this backend has no "still open, but nothing
  // available yet" vs. "permanently done" distinction to make (see
  // sys_iostream_eof()'s own doc) - which is every backend without a
  // live/async source (string, buffer, ...).
  bool (*eof)(sys_iostream_t *s);
} sys_iostream_ops_t;

struct sys_iostream_t {
  const sys_iostream_ops_t *ops;
  bool in_use;
  int peeked; // a byte sys_iostream_peek() read but the backend couldn't put
              // back, which sys_iostream_read() returns first, or
              // SYS_IOSTREAM_EOF
  sys_iostream_close_t on_close; // called once it's closed, or NULL
  void *on_close_user;           // its argument
  union {
    struct {
      const char *start; // original string, for absolute seeks
      size_t length;     // sys_string_bytes(start), computed once
      size_t pos;        // current offset from start, 0..length
    } string;
    struct {
      char *data;    // caller-owned, mutable
      size_t cap;    // total physical capacity, including the reserved
                     // trailing '\0' - never itself readable/seekable content
      size_t length; // current content length, 0..cap-1: always starts at
                     // 0 on open(), then only ever grown by write() -
                     // reads/seeks never go past this
      size_t pos;    // current offset from data, 0..length, shared by both
                     // reads and writes
    } buffer;
    struct {
      int value;
      bool readable;                    // its readiness can be watched
      bool watched;                     // the watcher has it (see posix/watch.h)
      bool ended;                       // a read's found its end
      int restore_flags;                // its flags before it was made
                                        // non-blocking to be watched, or -1
      sys_iostream_callback_t callback; // its readiness callback, or NULL
      void *userdata;
    } fd;
    struct {
      void *instance;
      sys_iostream_callback_t callback;
      void *userdata;
    } uart;
    struct {
      void *instance;
      sys_iostream_callback_t callback;
      void *userdata;
    } net;
    struct {
      void *instance; // the fs module's open file
    } fs;
  } backend;
};

///////////////////////////////////////////////////////////////////////////////
// FORWARD DECLARATIONS
//
// Backend implementations (string.c, ...) live in their own translation
// units and need this to build a stream; defined in iostream.c.

/** @brief Claims a free pool slot for a backend, or returns NULL if
 * SYS_IOSTREAM_CAPACITY streams are already open. */
sys_iostream_t *_sys_iostream_alloc(const sys_iostream_ops_t *ops);

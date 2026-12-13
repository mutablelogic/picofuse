/**
 * @file io.h
 * @brief Opaque byte streams for reading, writing, seeking, and readiness
 * notification.
 * @defgroup SystemDataStream Stream I/O
 * @ingroup SystemData
 *
 * A sys_iostream_t is a small, fixed set of primitives - peek, read,
 * write, seek, close - implemented differently per backend. Instances
 * come from a static pool (SYS_IOSTREAM_CAPACITY), never the heap, and
 * are constructed by a source-specific function rather than directly.
 * String-backed streams come from sys_string_read() and sys_string_open()
 * (sys/string.h). Platform standard streams are exposed through sys_stdin
 * and sys_stdout (sys/stdio.h), and files and devices, on a Mac or Linux,
 * through sys_file_open(). A backend can optionally support readiness
 * callbacks through sys_iostream_set_callback(). sys/rune.h's tokenizer and
 * sys/scanner.h's scanner are built entirely on this interface, so other
 * backends can support them without changing their APIs.
 *
 * Example - read a stream in two passes by seeking back to the start:
 * @code
 * sys_iostream_t *s = sys_string_read("hello");
 *
 * char buf[6] = {0};
 * sys_iostream_read(s, buf, 5); // buf == "hello"
 *
 * sys_iostream_seek(s, 0, true); // back to the start
 * sys_iostream_read(s, buf, 5); // buf == "hello" again
 *
 * sys_iostream_close(s);
 * @endcode
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @def SYS_IOSTREAM_CAPACITY
 * @ingroup SystemDataStream
 * @brief Maximum number of open streams.
 */
#ifndef SYS_IOSTREAM_CAPACITY
#define SYS_IOSTREAM_CAPACITY 8
#endif

/**
 * @def SYS_IOSTREAM_EOF
 * @ingroup SystemDataStream
 * @brief Value returned by sys_iostream_peek() at the end of a stream.
 */
#define SYS_IOSTREAM_EOF (-1)

///////////////////////////////////////////////////////////////////////////////
// TYPES

/**
 * @brief An opaque byte stream.
 * @ingroup SystemDataStream
 * @headerfile io.h picofuse/sys.h
 *
 * Instances come from a static pool (SYS_IOSTREAM_CAPACITY), with no heap
 * allocation. Streams are constructed by source-specific functions such as
 * sys_string_read() and sys_string_open(), or provided as platform standard
 * streams through sys_stdin and sys_stdout. Release caller-owned streams
 * with sys_iostream_close(); standard streams are released by sys_exit().
 */
typedef struct sys_iostream_t sys_iostream_t;

/**
 * @brief How a stream is used: readiness events, and how a file's opened.
 * @ingroup SystemDataStream
 *
 * Values may be combined with bitwise OR when registering interest in
 * multiple events, and they're also how sys_file_open() and fs_file_open()
 * open a file: for reading, writing, or both, and to write, made if it doesn't
 * exist, emptied, or appended to. As fopen()'s modes: `"r"` is read, `"w"`
 * write | create | truncate, `"a"` write | create | append, and `"r+"` read |
 * write.
 */
typedef enum sys_iostream_mode_t {
  /** @brief No event. */
  sys_iostream_event_none = 0,
  /** @brief Data is available to read. */
  sys_iostream_event_read = 1u,
  /** @brief The stream can accept output. */
  sys_iostream_event_write = 2u,
  /** @brief Opening a file to write: make it if it doesn't exist. Not an
   * event, so sys_iostream_set_callback() ignores it. */
  sys_iostream_event_create = 4u,
  /** @brief Opening a file to write: empty it. */
  sys_iostream_event_truncate = 8u,
  /** @brief Opening a file to write: each write's at its end, wherever it's
   * been sought to. */
  sys_iostream_event_append = 16u,
} sys_iostream_mode_t;

/**
 * @brief Every flag a file can be opened with.
 * @ingroup SystemDataStream
 */
#define SYS_IOSTREAM_FILE_MODES                                                \
  (sys_iostream_event_read | sys_iostream_event_write |                       \
   sys_iostream_event_create | sys_iostream_event_truncate |                  \
   sys_iostream_event_append)

/**
 * @brief Callback invoked when a stream becomes ready for I/O.
 * @ingroup SystemDataStream
 * @param stream Stream whose readiness changed.
 * @param events Readiness events that occurred.
 * @param userdata User-defined data pointer provided to
 * sys_iostream_set_callback().
 */
typedef void (*sys_iostream_callback_t)(sys_iostream_t *stream,
                                        sys_iostream_mode_t events,
                                        void *userdata);

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

/**
 * @brief Open a file, or a device such as `/dev/input/event0`, as a stream.
 * @ingroup SystemDataStream
 * @param path Its path.
 * @param mode @ref sys_iostream_event_read, @ref sys_iostream_event_write, or
 * both, OR'd, for reading, writing, or both; and to write, with
 * @ref sys_iostream_event_create to make it if it doesn't exist,
 * @ref sys_iostream_event_truncate to empty it, or
 * @ref sys_iostream_event_append to write at its end.
 * @return The stream, or NULL if it can't be opened, the mode's not one of
 * these, there's no stream left, or it isn't a Mac or Linux.
 *
 * Reads and writes don't block: a read returns 0 when nothing's waiting, and
 * sys_iostream_eof() is true once one has found its end, until it's sought.
 * A stream opened for reading supports sys_iostream_set_callback(), so it can
 * be read when it's ready, rather than polled. sys_iostream_close() closes the
 * file.
 */
extern sys_iostream_t *sys_file_open(const char *path, sys_iostream_mode_t mode);

/**
 * @brief Release a stream back to the pool.
 * @ingroup SystemDataStream
 * @param s The stream to close, or NULL (a no-op).
 *
 * Releases any resources the stream's source holds (nothing, for a
 * string-backed stream) and frees its pool slot for reuse.
 */
extern void sys_iostream_close(sys_iostream_t *s);

///////////////////////////////////////////////////////////////////////////////
// METHODS

/**
 * @brief Look at the next byte without consuming it.
 * @ingroup SystemDataStream
 * @param s The stream to peek at.
 * @return The next unread byte, as an unsigned value 0-255, or
 * SYS_IOSTREAM_EOF if the stream is at its end. Calling this repeatedly
 * without an intervening sys_iostream_read() returns the same byte every
 * time. If the stream can't seek back, such as standard input from a pipe,
 * the byte is kept until it's read, and the next sys_iostream_read()
 * returns only that byte.
 */
extern int sys_iostream_peek(sys_iostream_t *s);

/**
 * @brief Read bytes from a stream.
 * @ingroup SystemDataStream
 * @param s The stream to read from.
 * @param buf Destination buffer.
 * @param n Maximum number of bytes to read.
 * @return The number of bytes actually read into buf, which may be less
 * than n. 0 means the stream is at its end - it is not an error.
 */
extern size_t sys_iostream_read(sys_iostream_t *s, char *buf, size_t n);

/**
 * @brief Report whether a stream has permanently ended.
 * @ingroup SystemDataStream
 * @param s The stream to check, or NULL (returns false).
 * @return true if the stream will never produce more data (for example,
 * a network stream whose peer has closed the connection). false if it
 * might still produce more later, or if its backend doesn't distinguish
 * that from "nothing available right now" (the default for any backend
 * that doesn't implement this - a source with no background/async
 * arrival, such as a string or buffer, has no such distinction to make
 * in the first place, since sys_iostream_read() returning 0 already
 * means the same thing there: permanently done).
 *
 * Not the same question sys_iostream_peek() returning SYS_IOSTREAM_EOF
 * answers - that happens both when a stream is genuinely done *and* when
 * a live, asynchronously-fed one (a network connection) simply has
 * nothing available yet but is still open, with no way to tell those two
 * apart from that return value alone. sys_iostream_eof() is the
 * explicit version of that question, for a caller that needs to detect a
 * source actually going away rather than just quietly seeing "no data"
 * forever.
 */
extern bool sys_iostream_eof(sys_iostream_t *s);

/**
 * @brief Write bytes to a stream.
 * @ingroup SystemDataStream
 * @param s The stream to write to.
 * @param buf Source buffer.
 * @param n Number of bytes to write.
 * @return The number of bytes actually written, which may be less than
 * n (for example if the destination is full). 0 means nothing could be
 * written - for a read-only stream (such as one from sys_string_read()),
 * this is always the case.
 */
extern size_t sys_iostream_write(sys_iostream_t *s, const char *buf, size_t n);

/**
 * @brief Move a stream's read/write position.
 * @ingroup SystemDataStream
 * @param s The stream to seek.
 * @param offset Byte offset - absolute from the start when abs is true
 * (must be >= 0), otherwise relative to the current position (negative
 * moves backward).
 * @param abs true for an absolute seek, false for relative.
 * @return The resulting absolute position (>= 0) on success, or -1 if
 * the seek would go out of bounds - the position is left unchanged in
 * that case.
 */
extern ptrdiff_t sys_iostream_seek(sys_iostream_t *s, ptrdiff_t offset,
                                   bool abs);

/**
 * @brief Set a callback for stream readiness events.
 * @ingroup SystemDataStream
 * @param stream Stream to observe.
 * @param callback Callback to invoke, or NULL to remove the current callback.
 * @param userdata User-defined data pointer passed to callback.
 * @return true if the callback was registered, false if stream is NULL or its
 * backend does not support readiness notifications.
 *
 * On a Mac or Linux, sys_stdin and a stream from sys_file_open() opened for
 * reading call it on a thread of their own, each time more becomes readable,
 * so it should read all that's waiting, as it isn't called again for what's
 * left. Once it's removed, by passing NULL, it isn't running and isn't called
 * again, unless it's the callback removing itself.
 */
extern bool sys_iostream_set_callback(sys_iostream_t *stream,
                                      sys_iostream_callback_t callback,
                                      void *userdata);

/**
 * @brief Called once a stream's closed, with the user data it was set with.
 * @ingroup SystemDataStream
 */
typedef void (*sys_iostream_close_t)(void *user);

/**
 * @brief Sets what's called once a stream's closed, such as to free memory a
 * string stream reads, so a stream can be handed on with what's behind it.
 * @ingroup SystemDataStream
 * @param stream The stream.
 * @param callback Called on the thread which closes it, after its source's
 * closed and before its slot's free for another stream, or NULL for none.
 * @param user Passed to callback.
 * @return true, or false if stream is NULL.
 *
 * There's one, which replaces any set before. It's set while nothing else is
 * closing the stream. It shouldn't wait long, as a stream can be closed from
 * its own readiness callback, or from inside a network stack.
 */
extern bool sys_iostream_set_close_callback(sys_iostream_t *stream,
                                            sys_iostream_close_t callback,
                                            void *user);

///////////////////////////////////////////////////////////////////////////////

#ifdef __cplusplus
}
#endif

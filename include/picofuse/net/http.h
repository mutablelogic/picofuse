/**
 * @file http.h
 * @brief HTTP/1.1 heads, written to and read from streams, without
 * allocating.
 * @defgroup NetworkHTTP HTTP
 * @ingroup Network
 *
 * A head is a start line - a request's method, target and version, or a
 * response's version, status and reason - then its headers, then a blank
 * line. Neither side holds one whole.
 *
 * A net_http_writer_t writes a head a piece at a time, straight to a stream:
 * the start line, each header, then the end. The body, if there is one, is
 * then written to the stream itself.
 *
 * A net_http_reader_t reads a head a line at a time into a buffer of the
 * caller's, as long as the longest line, and calls back with each: the start
 * line, then each header. What a callback's given lasts until it returns, so
 * it keeps what it needs - a Content-Length, say. Reading takes one byte at a
 * time, so it stops exactly at the blank line, and the body is left in the
 * stream to be read from there.
 *
 * Neither waits, so they suit a socket's non-blocking stream (net.h): call
 * either as often as the stream is writable or readable, until it returns 1.
 *
 * @code
 * // A client
 * net_http_writer_t w = {.s = conn};
 * while (net_http_write_request(&w, "GET", "/", 11) == 0) {} // or wait for conn
 * while (net_http_write_header(&w, "Host", "example.com") == 0) {}
 * while (net_http_write_end(&w) == 0) {}
 *
 * static bool on_response(net_http_reader_t *r, uint8_t version,
 *                         uint16_t status, const char *reason) { ... }
 * static bool on_header(net_http_reader_t *r, const char *key,
 *                       const char *value) { ... }
 *
 * char line[256];
 * net_http_reader_t reader = {.s = conn, .line = line, .cap = sizeof(line),
 *                             .response = on_response, .header = on_header};
 * while (net_http_read(&reader) == 0) {} // or wait for conn
 * // then the body from conn
 * @endcode
 */
#pragma once
#include <picofuse/sys/io.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

///////////////////////////////////////////////////////////////////////////////
// TYPES

/**
 * @brief Writes a head to a stream, a piece at a time.
 * @ingroup NetworkHTTP
 *
 * Set s, and leave the rest zero.
 */
typedef struct {
  sys_iostream_t *s; ///< Where it's written
  size_t offset;     ///< How much of the piece being written it's taken (private)
} net_http_writer_t;

typedef struct net_http_reader_t net_http_reader_t;

/**
 * @brief Reads a head from a stream, a line at a time, calling back with each.
 * @ingroup NetworkHTTP
 *
 * Set s, line and cap, and the callbacks for what's expected, and leave the
 * rest zero. A start line which begins "HTTP/" is a response's, and any other
 * a request's; one with no callback for it is refused, so a server sets only
 * request, and a client only response. A callback returns false to refuse
 * what it's given, and the read then returns -1.
 */
struct net_http_reader_t {
  sys_iostream_t *s; ///< Where it's read from
  char *line;        ///< A buffer for a line at a time
  size_t cap;        ///< Its size: one more than the longest line allowed

  /// A request's start line. The target, "/path?query" say, can be changed in
  /// place, so net_url_parse() can parse it into itself.
  bool (*request)(net_http_reader_t *r, const char *method, char *target,
                  uint8_t version);

  /// A response's start line. The reason may be empty.
  bool (*response)(net_http_reader_t *r, uint8_t version, uint16_t status,
                   const char *reason);

  /// A header, its value without spaces around it. NULL to ignore them.
  bool (*header)(net_http_reader_t *r, const char *key, const char *value);

  void *userdata; ///< For the callbacks

  size_t len;    ///< How much of a line's been read (private)
  uint8_t phase; ///< Whether the start line's been read (private)
  bool cr;       ///< Whether a CR's just been read (private)
};

///////////////////////////////////////////////////////////////////////////////
// WRITING

/**
 * @brief Write a request's start line: "GET /path HTTP/1.1", say.
 * @ingroup NetworkHTTP
 * @param w The writer.
 * @param method A token, such as "GET".
 * @param target What's asked for, such as net_url_to_request() writes: not
 * empty, and without spaces or control characters.
 * @param version 10 or 11 for HTTP/1.0 or 1.1, or 0 for 11.
 * @return 1 once it's written; 0 to call again, with the same arguments, when
 * the stream is writable; -1 if an argument's invalid, before anything's
 * written.
 */
extern int net_http_write_request(net_http_writer_t *w, const char *method,
                                  const char *target, uint8_t version);

/**
 * @brief Write a response's start line: "HTTP/1.1 200 OK", say.
 * @ingroup NetworkHTTP
 * @param w The writer.
 * @param version 10 or 11 for HTTP/1.0 or 1.1, or 0 for 11.
 * @param status 100 to 999.
 * @param reason "OK", say, without control characters other than a tab; or
 * NULL for the usual one for the status, if there is one.
 * @return As net_http_write_request().
 */
extern int net_http_write_response(net_http_writer_t *w, uint8_t version,
                                   uint16_t status, const char *reason);

/**
 * @brief Write a header: "Key: value".
 * @ingroup NetworkHTTP
 * @param w The writer.
 * @param key A token, such as "Content-Type".
 * @param value Without control characters other than a tab, so it can't start
 * another line.
 * @return As net_http_write_request().
 */
extern int net_http_write_header(net_http_writer_t *w, const char *key,
                                 const char *value);

/**
 * @brief Write the blank line which ends a head. What follows is the body.
 * @ingroup NetworkHTTP
 * @return As net_http_write_request().
 */
extern int net_http_write_end(net_http_writer_t *w);

///////////////////////////////////////////////////////////////////////////////
// READING

/**
 * @brief Read a head from a stream, as much as has arrived, calling back with
 * each line.
 * @ingroup NetworkHTTP
 * @param r The reader.
 * @return 1 once its blank line has been read, with the stream left at the
 * body, and the reader ready for another head; 0 to call again when the
 * stream is readable; -1 if the head is malformed, a line doesn't fit in the
 * buffer, the start line has no callback, a callback refuses what it's given,
 * or the stream ends first. Empty lines before the start line are skipped, a
 * line may end with a bare LF, and folded header lines are refused.
 */
extern int net_http_read(net_http_reader_t *r);

#ifdef __cplusplus
}
#endif

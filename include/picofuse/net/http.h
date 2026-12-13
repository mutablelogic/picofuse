/**
 * @file http.h
 * @brief HTTP/1.1 request and response heads, read from and written to
 * streams.
 * @defgroup NetworkHTTP HTTP
 * @ingroup Network
 *
 * A head is the start line - a request's method, target and version, or a
 * response's version, status and reason - then its headers, then a blank
 * line. A net_http_request_t or net_http_response_t holds one: its start
 * line in fields you set or read, and its headers in a buffer of its own,
 * allocated once by net_http_request_init() or net_http_response_init() and
 * reached through the functions here.
 *
 * Reading and writing never wait, so they suit a socket's non-blocking
 * stream (net.h): call either as often as the stream is readable or writable,
 * until it returns 1. How far it's got is kept with the headers, so a request
 * or response is read or written by one caller at a time, and isn't changed
 * until it's done.
 *
 * Reading takes one byte at a time, so it stops exactly at the blank line,
 * and what follows - the body - is left in the stream to be read from there.
 *
 * @code
 * // A client
 * net_http_request_t req = {.method = "GET", .target = "/"};
 * net_http_request_init(&req, 512);
 * net_http_request_add_header(&req, "Host", "example.com");
 * net_http_request_add_header(&req, "Connection", "close");
 * while (net_http_request_write(conn, &req) == 0) {
 *   // wait for conn to be writable
 * }
 *
 * net_http_response_t resp;
 * net_http_response_init(&resp, 1024);
 * while (net_http_response_read(conn, &resp) == 0) {
 *   // wait for conn to be readable
 * }
 * // resp.status, net_http_response_header(&resp, "Content-Type"), then the
 * // body from conn
 * net_http_response_deinit(&resp);
 * net_http_request_deinit(&req);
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
 * @brief A head's headers, and how far it's been read or written (private).
 * @ingroup NetworkHTTP
 */
typedef struct net_http_header_t net_http_header_t;

/**
 * @brief An HTTP request's head.
 * @ingroup NetworkHTTP
 *
 * Set method and target to write one. Once one's read, they point into its
 * headers' buffer, until it's reset or deinitialized.
 */
typedef struct {
  const char *method;         ///< "GET", say: a token
  const char *target;         ///< "/path?query", as net_url_to_request() writes
  uint8_t version;            ///< 10 or 11 for HTTP/1.0 or 1.1; 0 writes 11
  net_http_header_t *headers; ///< Private
} net_http_request_t;

/**
 * @brief An HTTP response's head.
 * @ingroup NetworkHTTP
 *
 * Set status, and maybe reason, to write one. Once one's read, reason points
 * into its headers' buffer, until it's reset or deinitialized.
 */
typedef struct {
  uint8_t version;            ///< 10 or 11 for HTTP/1.0 or 1.1; 0 writes 11
  uint16_t status;            ///< 200, say: 100 to 999
  const char *reason;         ///< "OK", say; NULL writes the usual one
  net_http_header_t *headers; ///< Private
} net_http_response_t;

///////////////////////////////////////////////////////////////////////////////
// REQUESTS

/**
 * @brief Allocate a request's headers.
 * @ingroup NetworkHTTP
 * @param req The request, whose other fields are left as they are.
 * @param cap The size of its buffer, which never grows: it holds every
 * header's key and value, each with a NUL, and when one's read, its start line.
 * @return false if there's no memory.
 */
extern bool net_http_request_init(net_http_request_t *req, size_t cap);

/**
 * @brief Free a request's headers.
 * @ingroup NetworkHTTP
 * @param req The request, or one which wasn't initialized or failed to be
 * (a no-op).
 */
extern void net_http_request_deinit(net_http_request_t *req);

/**
 * @brief Empty a request, to read or write another, on the same connection
 * say. Its method and target are set to NULL, and its version to 0.
 * @ingroup NetworkHTTP
 */
extern void net_http_request_reset(net_http_request_t *req);

/**
 * @brief Add a header, after any already added. A key may be added more than
 * once.
 * @ingroup NetworkHTTP
 * @return false if the key isn't a token, the value has a control character
 * other than a tab, or it doesn't fit.
 */
extern bool net_http_request_add_header(net_http_request_t *req, const char *key,
                                        const char *value);

/**
 * @brief A header's first value, its key compared without case, or NULL.
 * @ingroup NetworkHTTP
 */
extern const char *net_http_request_header(const net_http_request_t *req,
                                           const char *key);

/**
 * @brief Each header in turn.
 * @ingroup NetworkHTTP
 * @param req The request.
 * @param iter Where it's got to: 0 to start.
 * @param key Set to the next header's key.
 * @param value Set to its value.
 * @return false when there are no more.
 */
extern bool net_http_request_next_header(const net_http_request_t *req,
                                         size_t *iter, const char **key,
                                         const char **value);

/**
 * @brief Write a request's head to a stream, as much as it takes.
 * @ingroup NetworkHTTP
 * @return 1 once it's all written; 0 to call again when the stream is
 * writable; -1 if the method isn't a token, the target is empty or has a
 * space or control character, or the version isn't 0, 10 or 11.
 */
extern int net_http_request_write(sys_iostream_t *s, net_http_request_t *req);

/**
 * @brief Read a request's head from a stream, as much as has arrived.
 * @ingroup NetworkHTTP
 * @return 1 once its blank line has been read, with the stream left at the
 * body; 0 to call again when the stream is readable; -1 if the head is
 * malformed, the stream ends before it, or it doesn't fit in the buffer.
 * Empty lines before the request line are skipped, and a line may end with
 * a bare LF. A read starts by emptying the request, so its headers are only
 * what's read; once it's read, headers can be added after them.
 */
extern int net_http_request_read(sys_iostream_t *s, net_http_request_t *req);

///////////////////////////////////////////////////////////////////////////////
// RESPONSES

/**
 * @brief Allocate a response's headers, as net_http_request_init().
 * @ingroup NetworkHTTP
 */
extern bool net_http_response_init(net_http_response_t *resp, size_t cap);

/**
 * @brief Free a response's headers, as net_http_request_deinit().
 * @ingroup NetworkHTTP
 */
extern void net_http_response_deinit(net_http_response_t *resp);

/**
 * @brief Empty a response, as net_http_request_reset(). Its reason is set to
 * NULL, and its version and status to 0.
 * @ingroup NetworkHTTP
 */
extern void net_http_response_reset(net_http_response_t *resp);

/**
 * @brief Add a header, as net_http_request_add_header().
 * @ingroup NetworkHTTP
 */
extern bool net_http_response_add_header(net_http_response_t *resp,
                                         const char *key, const char *value);

/**
 * @brief A header's first value, as net_http_request_header().
 * @ingroup NetworkHTTP
 */
extern const char *net_http_response_header(const net_http_response_t *resp,
                                            const char *key);

/**
 * @brief Each header in turn, as net_http_request_next_header().
 * @ingroup NetworkHTTP
 */
extern bool net_http_response_next_header(const net_http_response_t *resp,
                                          size_t *iter, const char **key,
                                          const char **value);

/**
 * @brief Write a response's head to a stream, as net_http_request_write().
 * @ingroup NetworkHTTP
 * @return As net_http_request_write(); -1 if the status isn't 100 to 999, the
 * reason has a control character other than a tab, or the version isn't 0,
 * 10 or 11.
 */
extern int net_http_response_write(sys_iostream_t *s, net_http_response_t *resp);

/**
 * @brief Read a response's head from a stream, as net_http_request_read().
 * @ingroup NetworkHTTP
 */
extern int net_http_response_read(sys_iostream_t *s, net_http_response_t *resp);

#ifdef __cplusplus
}
#endif

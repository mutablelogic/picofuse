/**
 * @file url.h
 * @brief URLs: parsing, writing, escaping and resolving.
 * @defgroup NetworkURL URLs
 * @ingroup Network
 *
 * A net_url_t is a URL in parts (RFC 3986), each a C string, or NULL when
 * the URL hasn't one. It's transparent: set its fields to build one, and
 * read them after net_url_parse(), which writes each part into a buffer
 * the fields then point into. Nothing is allocated.
 *
 * The path and query are held as written, still escaped, so that an escaped
 * '/', '?' or '&' stays part of a segment, key or value rather than becoming
 * a delimiter. Decode a segment, key or value with net_url_parse_escaped()
 * when reading one, and escape it with net_url_escape() when building one.
 * The other parts are held decoded, and escaped again when written.
 *
 * The conventions are those of sys/string.h. A parser takes a string and
 * its length, 0 for up to its terminator, and fails on anything but exactly
 * one of what it parses. A writer returns the full length, as sys_sprintf()
 * does, and always NUL-terminates when it has room for a byte.
 *
 * @code
 * char out[128];
 * net_url_t url;
 * if (net_url_parse("http://example.com/a%20b?x=1", 0, &url, out, sizeof(out))) {
 *   // url.host "example.com", url.path "/a%20b", url.query "x=1"
 *   char req[128];
 *   net_url_to_request(&url, req, sizeof(req)); // "/a%20b?x=1"
 *   uint16_t port = net_url_port(&url);         // 80
 * }
 * @endcode
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

///////////////////////////////////////////////////////////////////////////////
// TYPES

/**
 * @brief A URL in parts.
 * @ingroup NetworkURL
 *
 * Each part is NULL when the URL hasn't one, and an empty string when it
 * has one which is empty: "http://example.com?" has an empty query, and
 * "http://example.com" none. The path is the exception, NULL when empty,
 * since every URL has one.
 */
typedef struct {
  const char *scheme;   ///< Lowercased when parsed, without the ':'
  const char *user;     ///< Decoded
  const char *password; ///< Decoded
  const char *host;     ///< Decoded; an IPv6 address without its brackets.
                        ///< Not NULL whenever there's an authority ("//")
  uint16_t port;        ///< As written, or 0 for none
  const char *path;     ///< As written, still escaped
  const char *query;    ///< As written, still escaped, without the '?'
  const char *fragment; ///< Decoded, without the '#'
} net_url_t;

/**
 * @brief Which part of a URL is escaped or decoded.
 * @ingroup NetworkURL
 *
 * Letters, digits, '-', '.', '_' and '~' are never escaped. Beyond those, a
 * part keeps what can appear in it unescaped.
 */
typedef enum {
  net_url_part_path,     ///< A whole path: keeps '/', ':', '@' and !$&'()*+,;=
  net_url_part_segment,  ///< One path segment: as a path, but escapes '/'
  net_url_part_query,    ///< A query key or value: keeps nothing else, and
                         ///< '+' decodes as a space
  net_url_part_fragment, ///< A fragment: as a path, and keeps '?'
  net_url_part_userinfo, ///< A user or password: keeps !$&'()*+,;=
  net_url_part_host,     ///< A host name: keeps !$&'()*+,;=
} net_url_part_t;

///////////////////////////////////////////////////////////////////////////////
// METHODS

/**
 * @brief Parse a URL, or a reference relative to one.
 * @ingroup NetworkURL
 * @param str The URL. Always NUL-terminated if len is 0.
 * @param len Its length, or 0 for up to its NUL terminator. Either way, str
 * must be exactly one URL and nothing else: only what RFC 3986 allows - no
 * spaces, control characters or bytes over 0x7F - brackets only around an
 * IPv6 address, and every '%' followed by two hex digits.
 * @param url Where to put the parts, which point into out. Left unchanged
 * unless it's parsed.
 * @param out Where the parts are written, each NUL-terminated. It may be str
 * itself, parsing in place - a request's target in the buffer it was received
 * in, say - since no part is written later in out than it's found in str. The
 * byte after str's length may then be overwritten.
 * @param cap Capacity of out. One more than str's length always fits.
 * @return true if it's parsed, false if it isn't a URL, a decoded part has
 * a NUL, the port is 0 or more than 65535, a relative path's first segment
 * has a ':', or out is too small. On false, out may
 * have been written to.
 */
extern bool net_url_parse(const char *str, size_t len, net_url_t *url,
                          char *out, size_t cap);

/**
 * @brief Write a URL.
 * @ingroup NetworkURL
 * @param url The URL. Its path and query are written as they are, but for
 * any character which can't appear in them, which is escaped; the other parts
 * are escaped as they're written.
 * @param buf Destination buffer, or NULL to just get the length.
 * @param cap Capacity of buf, including the NUL terminator, which is always
 * written if cap is more than 0.
 * @return The URL's length, which may be more than fits - the same as
 * sys_sprintf(). A URL with a host and a path which doesn't start with '/'
 * has one put in between, and a path which could be read as something else -
 * as an authority, or as a scheme - is written with "/." or "./" before it.
 */
extern size_t net_url_to_string(const net_url_t *url, char *buf, size_t cap);

/**
 * @brief Write a URL's host and port, as for an HTTP request's Host header.
 * @ingroup NetworkURL
 * @param url The URL.
 * @param buf Destination buffer, or NULL to just get the length.
 * @param cap Capacity of buf, including the NUL terminator, which is always
 * written if cap is more than 0.
 * @return The length, as net_url_to_string(): the host, escaped, or in
 * brackets if it's an IPv6 address, then ':' and the port if it has one. 0,
 * with nothing written, if it has no host.
 */
extern size_t net_url_to_host(const net_url_t *url, char *buf, size_t cap);

/**
 * @brief Write the target of an HTTP request for a URL: its path and query.
 * @ingroup NetworkURL
 * @param url The URL.
 * @param buf Destination buffer, or NULL to just get the length.
 * @param cap Capacity of buf, including the NUL terminator, which is always
 * written if cap is more than 0.
 * @return The length, as net_url_to_string(). The path and query are written as
 * by net_url_to_string(), and the path is "/" when there's none; the fragment is never written.
 */
extern size_t net_url_to_request(const net_url_t *url, char *buf, size_t cap);

/**
 * @brief A URL's port, or its scheme's when it hasn't one.
 * @ingroup NetworkURL
 * @return The port, the default for http, https, ws, wss, mqtt and mqtts, or
 * 0 if there's neither.
 */
extern uint16_t net_url_port(const net_url_t *url);

/**
 * @brief Escape a part of a URL.
 * @ingroup NetworkURL
 * @param str The string to escape.
 * @param len Its length, or 0 for up to its NUL terminator.
 * @param part Which part of a URL it is, which decides what's escaped.
 * @param buf Destination buffer, or NULL to just get the length.
 * @param cap Capacity of buf, including the NUL terminator, which is always
 * written if cap is more than 0.
 * @return The escaped length, which may be more than fits - the same as
 * sys_sprintf(). Escapes are "%" and two uppercase hex digits.
 */
extern size_t net_url_escape(const char *str, size_t len, net_url_part_t part,
                             char *buf, size_t cap);

/**
 * @brief Decode a part of a URL.
 * @ingroup NetworkURL
 * @param str The string to decode.
 * @param len Its length, or 0 for up to its NUL terminator.
 * @param part Which part of a URL it is: only @ref net_url_part_query decodes
 * differently, with '+' as a space.
 * @param out Destination buffer, or NULL to just get the length. The decoded
 * string isn't NUL-terminated, and may contain NULs. It may be str itself,
 * decoding in place, since decoding never makes it longer.
 * @param cap Capacity of out.
 * @return The decoded length, which may be more than cap, in which case only
 * cap bytes are written (the same as sys_string_parse_quoted()), or -1 if a
 * '%' isn't followed by two hex digits.
 */
extern ptrdiff_t net_url_parse_escaped(const char *str, size_t len,
                                       net_url_part_t part, char *out,
                                       size_t cap);

/**
 * @brief Resolve a reference against a base URL, as a browser follows a link.
 * @ingroup NetworkURL
 * @param base The URL the reference is relative to.
 * @param ref The reference, as net_url_parse() takes it: "page.html",
 * "../up", "/root", "?query", "//host/path", or a whole URL.
 * @param len Its length, or 0 for up to its NUL terminator.
 * @param url Where to put the resolved URL, whose parts point into out. Left
 * unchanged unless it's resolved. It may be base.
 * @param out Where the parts are written, which mustn't overlap base's.
 * @param cap Capacity of out. Room for ref, base written by
 * net_url_to_string(), and 8 bytes more, always fits.
 * @return true if it's resolved, false if ref isn't a reference, as for
 * net_url_parse(), or out is too small. The path has its escaped letters,
 * digits and "-._~" decoded, then its "." and ".." segments removed (RFC
 * 3986, sections 6.2.2.2 and 5.2), so it's the way for a server to normalize
 * a request's target: resolve it against a base whose path is "/".
 */
extern bool net_url_resolve(const net_url_t *base, const char *ref, size_t len,
                            net_url_t *url, char *out, size_t cap);

#ifdef __cplusplus
}
#endif

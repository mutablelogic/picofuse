#include <picofuse/net.h>
#include <string.h>

///////////////////////////////////////////////////////////////////////////////
// TYPES

// What's written, counting past what fits, as sys_sprintf() does
typedef struct {
  char *buf;
  size_t cap;
  size_t len;
} _builder_t;

// Where net_url_parse() writes the parts it decodes
typedef struct {
  char *out;
  size_t cap;
  size_t used;
} _writer_t;

///////////////////////////////////////////////////////////////////////////////
// CHARACTERS

static bool _is_alpha(char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

static bool _is_digit(char c) { return c >= '0' && c <= '9'; }

static int _hex(char c) {
  if (c >= '0' && c <= '9') {
    return c - '0';
  }
  if (c >= 'a' && c <= 'f') {
    return c - 'a' + 10;
  }
  if (c >= 'A' && c <= 'F') {
    return c - 'A' + 10;
  }
  return -1;
}

static char _lower(char c) { return (c >= 'A' && c <= 'Z') ? c - 'A' + 'a' : c; }

// Whether a character is written unescaped in a part
static bool _keep(char c, net_url_part_t part) {
  if (_is_alpha(c) || _is_digit(c) || c == '-' || c == '.' || c == '_' ||
      c == '~') {
    return true;
  }
  if (part == net_url_part_query) {
    return false;
  }
  if (c != '\0' && strchr("!$&'()*+,;=", c) != NULL) {
    return true;
  }
  switch (part) {
  case net_url_part_path:
    return c == '/' || c == ':' || c == '@';
  case net_url_part_segment:
    return c == ':' || c == '@';
  case net_url_part_fragment:
    return c == '/' || c == ':' || c == '@' || c == '?';
  default:
    return false;
  }
}

///////////////////////////////////////////////////////////////////////////////
// BUILDING

static void _put(_builder_t *b, char c) {
  if (b->buf != NULL && b->len + 1 < b->cap) {
    b->buf[b->len] = c;
  }
  b->len++;
}

static void _puts(_builder_t *b, const char *s) {
  while (*s != '\0') {
    _put(b, *s++);
  }
}

static void _put_escaped(_builder_t *b, const char *s, size_t n,
                         net_url_part_t part) {
  static const char hex[] = "0123456789ABCDEF";
  for (size_t i = 0; i < n; i++) {
    char c = s[i];
    if (_keep(c, part)) {
      _put(b, c);
    } else {
      _put(b, '%');
      _put(b, hex[(unsigned char)c >> 4]);
      _put(b, hex[(unsigned char)c & 0x0F]);
    }
  }
}

// Write a part held as written: only what can't appear in it is escaped
static void _put_raw(_builder_t *b, const char *s, net_url_part_t part) {
  for (; *s != '\0'; s++) {
    if (*s == '%') {
      _put(b, '%');
    } else {
      _put_escaped(b, s, 1, part);
    }
  }
}

static void _put_port(_builder_t *b, uint16_t port) {
  char digits[5];
  int n = 0;
  do {
    digits[n++] = (char)('0' + port % 10);
    port /= 10;
  } while (port > 0);
  while (n > 0) {
    _put(b, digits[--n]);
  }
}

// The host, in brackets if it's an IPv6 address, and the port if there's one
static bool _is_ipv6(const char *s, size_t n) {
  char str[48];
  net_addr_t addr;
  if (n >= sizeof(str)) {
    return false;
  }
  memcpy(str, s, n);
  str[n] = '\0';
  return net_addr_parse(str, &addr) && addr.family == net_addr_family_v6;
}

static void _put_host(_builder_t *b, const net_url_t *url) {
  if (_is_ipv6(url->host, strlen(url->host))) {
    _put(b, '[');
    _puts(b, url->host);
    _put(b, ']');
  } else {
    _put_escaped(b, url->host, strlen(url->host), net_url_part_host);
  }
  if (url->port != 0) {
    _put(b, ':');
    _put_port(b, url->port);
  }
}

static size_t _end(_builder_t *b) {
  if (b->buf != NULL && b->cap > 0) {
    b->buf[b->len < b->cap ? b->len : b->cap - 1] = '\0';
  }
  return b->len;
}

///////////////////////////////////////////////////////////////////////////////
// DECODING

// Decode str into out, or measure with out NULL; -1 for a malformed escape
static ptrdiff_t _decode(const char *str, size_t len, net_url_part_t part,
                         char *out, size_t cap) {
  size_t n = 0;
  for (size_t i = 0; i < len; i++) {
    char c = str[i];
    if (c == '%') {
      if (i + 2 >= len) {
        return -1;
      }
      int hi = _hex(str[i + 1]), lo = _hex(str[i + 2]);
      if (hi < 0 || lo < 0) {
        return -1;
      }
      c = (char)((hi << 4) | lo);
      i += 2;
    } else if (c == '+' && part == net_url_part_query) {
      c = ' ';
    }
    if (out != NULL && n < cap) {
      out[n] = c;
    }
    n++;
  }
  return (ptrdiff_t)n;
}

// Copy n bytes of src into the writer, NUL-terminated, decoding them unless
// raw. NULL if they don't fit, are malformed, or decode to a NUL.
static char *_write(_writer_t *w, const char *src, size_t n, net_url_part_t part,
                    bool raw) {
  ptrdiff_t size = raw ? (ptrdiff_t)n : _decode(src, n, part, NULL, 0);
  if (size < 0 || w->out == NULL || w->cap - w->used < (size_t)size + 1 ||
      w->used > w->cap) {
    return NULL;
  }
  char *dst = w->out + w->used;
  if (raw) {
    memmove(dst, src, n);
  } else {
    _decode(src, n, part, dst, (size_t)size);
    if (memchr(dst, '\0', (size_t)size) != NULL) {
      return NULL;
    }
  }
  dst[size] = '\0';
  w->used += (size_t)size + 1;
  return dst;
}

///////////////////////////////////////////////////////////////////////////////
// PARSING

static const char *_find(const char *p, const char *end, const char *any) {
  while (p < end && strchr(any, *p) == NULL) {
    p++;
  }
  return p;
}

// Where a part is in the string: absent when p is NULL
typedef struct {
  const char *p;
  size_t n;
} _slice_t;

static _slice_t _slice(const char *from, const char *to) {
  _slice_t s = {from, (size_t)(to - from)};
  return s;
}

// Write a part, if it's there
static bool _write_part(_writer_t *w, _slice_t s, net_url_part_t part, bool raw,
                        const char **field) {
  if (s.p == NULL) {
    return true;
  }
  return (*field = _write(w, s.p, s.n, part, raw)) != NULL;
}

static bool _parse(const char *str, size_t len, net_url_t *url, _writer_t *w) {
  const char *p = str, *end = str + len;
  _slice_t scheme = {0}, user = {0}, password = {0}, host = {0}, path = {0},
           query = {0}, fragment = {0};
  bool host_raw = false;
  uint32_t port = 0;

  // Only what a URI may contain, and every escape whole
  for (size_t i = 0; i < len; i++) {
    char c = str[i];
    if (!_keep(c, net_url_part_fragment) && c != '%' && c != '#' && c != '[' &&
        c != ']') {
      return false;
    }
    if (c == '%' && (i + 2 >= len || _hex(str[i + 1]) < 0 || _hex(str[i + 2]) < 0)) {
      return false;
    }
  }

  // Find every part before writing any, since out may be str

  // Scheme
  if (p < end && _is_alpha(*p)) {
    const char *s = p + 1;
    while (s < end && (_is_alpha(*s) || _is_digit(*s) || *s == '+' || *s == '-' ||
                       *s == '.')) {
      s++;
    }
    if (s < end && *s == ':') {
      scheme = _slice(p, s);
      p = s + 1;
    }
  }

  // Authority
  if (end - p >= 2 && p[0] == '/' && p[1] == '/') {
    p += 2;
    const char *auth_end = _find(p, end, "/?#");

    // User and password, up to the last '@'
    const char *at = NULL;
    for (const char *s = p; s < auth_end; s++) {
      if (*s == '@') {
        at = s;
      }
    }
    if (at != NULL) {
      const char *colon = _find(p, at, ":");
      if (_find(p, at, "[]") != at) {
        return false;
      }
      user = _slice(p, colon);
      if (colon < at) {
        password = _slice(colon + 1, at);
      }
      p = at + 1;
    }

    // Host, an IPv6 address in brackets
    const char *q;
    if (p < auth_end && *p == '[') {
      const char *close = _find(p, auth_end, "]");
      if (close == auth_end || !_is_ipv6(p + 1, (size_t)(close - p - 1))) {
        return false;
      }
      host = _slice(p + 1, close);
      host_raw = true;
      q = close + 1;
      if (q < auth_end && *q != ':') {
        return false;
      }
    } else {
      q = _find(p, auth_end, ":");
      if (_find(p, q, "[]") != q) {
        return false;
      }
      host = _slice(p, q);
    }

    // Port, which may be empty
    if (q < auth_end) {
      for (const char *s = q + 1; s < auth_end; s++) {
        if (!_is_digit(*s) || (port = port * 10 + (uint32_t)(*s - '0')) > 65535) {
          return false;
        }
      }
      // Not to be mistaken for no port
      if (port == 0 && q + 1 < auth_end) {
        return false;
      }
    }
    p = auth_end;
  }

  // Path, absent when empty
  const char *path_end = _find(p, end, "?#");
  if (scheme.p == NULL && host.p == NULL) {
    // A relative path's first segment can't have a ':', or it'd be a scheme
    const char *segment_end = _find(p, path_end, "/");
    if (_find(p, segment_end, ":") != segment_end) {
      return false;
    }
  }
  if (_find(p, end, "[]") != end) {
    return false;
  }
  if (path_end > p) {
    path = _slice(p, path_end);
  }
  p = path_end;

  // Query, as written
  if (p < end && *p == '?') {
    const char *query_end = _find(p + 1, end, "#");
    query = _slice(p + 1, query_end);
    p = query_end;
  }

  // Fragment
  if (p < end) {
    fragment = _slice(p + 1, end);
  }

  // Write them in the order they were found. Each is written no later in out
  // than it's found in str, so writing into str never overtakes what's still
  // to be read: every part but the path has a delimiter which isn't written,
  // and the path's NUL takes the place of the "//" before a host
  net_url_t u = {0};
  u.port = (uint16_t)port;
  if (!_write_part(w, scheme, net_url_part_path, true, &u.scheme)) {
    return false;
  }
  if (u.scheme != NULL) {
    for (char *c = (char *)u.scheme; *c != '\0'; c++) {
      *c = _lower(*c);
    }
  }
  if (!_write_part(w, user, net_url_part_userinfo, false, &u.user) ||
      !_write_part(w, password, net_url_part_userinfo, false, &u.password) ||
      !_write_part(w, host, net_url_part_host, host_raw, &u.host) ||
      !_write_part(w, path, net_url_part_path, true, &u.path) ||
      !_write_part(w, query, net_url_part_query, true, &u.query) ||
      !_write_part(w, fragment, net_url_part_fragment, false, &u.fragment)) {
    return false;
  }
  *url = u;
  return true;
}

// Decode escaped letters, digits and "-._~" in place, which mean the same
// either way (RFC 3986, section 6.2.2.2), so "%2E%2E" is removed as ".."
static void _decode_unreserved(char *p) {
  size_t o = 0;
  for (size_t i = 0; p[i] != '\0'; i++) {
    char c = p[i];
    if (c == '%' && _hex(p[i + 1]) >= 0 && _hex(p[i + 2]) >= 0) {
      char d = (char)((_hex(p[i + 1]) << 4) | _hex(p[i + 2]));
      if (_is_alpha(d) || _is_digit(d) || d == '-' || d == '.' || d == '_' ||
          d == '~') {
        c = d;
        i += 2;
      }
    }
    p[o++] = c;
  }
  p[o] = '\0';
}

// Remove "." and ".." segments from a NUL-terminated path, in place: what's
// written never overtakes what's read (RFC 3986, section 5.2.4)
static void _remove_dots(char *p) {
  size_t n = strlen(p), i = 0, o = 0;
  while (i < n) {
    const char *in = p + i;
    size_t rest = n - i;
    if (rest >= 3 && memcmp(in, "../", 3) == 0) {
      i += 3;
    } else if (rest >= 2 && memcmp(in, "./", 2) == 0) {
      i += 2;
    } else if (rest >= 3 && memcmp(in, "/./", 3) == 0) {
      i += 2;
    } else if (rest == 2 && memcmp(in, "/.", 2) == 0) {
      i += 1;
      p[i] = '/';
    } else if ((rest >= 4 && memcmp(in, "/../", 4) == 0) ||
               (rest == 3 && memcmp(in, "/..", 3) == 0)) {
      // As "/", then the last segment written is removed
      if (rest == 3) {
        i += 2;
        p[i] = '/';
      } else {
        i += 3;
      }
      while (o > 0 && p[o - 1] != '/') {
        o--;
      }
      if (o > 0) {
        o--;
      }
    } else if ((rest == 1 && in[0] == '.') ||
               (rest == 2 && memcmp(in, "..", 2) == 0)) {
      i = n;
    } else {
      do {
        p[o++] = p[i++];
      } while (i < n && p[i] != '/');
    }
  }
  p[o] = '\0';
}

///////////////////////////////////////////////////////////////////////////////
// PUBLIC METHODS

bool net_url_parse(const char *str, size_t len, net_url_t *url, char *out,
                   size_t cap) {
  if (str == NULL || url == NULL) {
    return false;
  }
  _writer_t w = {out, cap, 0};
  return _parse(str, len == 0 ? strlen(str) : len, url, &w);
}

size_t net_url_to_string(const net_url_t *url, char *buf, size_t cap) {
  _builder_t b = {buf, cap, 0};
  if (url == NULL) {
    return _end(&b);
  }
  const char *path = url->path != NULL ? url->path : "";
  if (url->scheme != NULL) {
    _puts(&b, url->scheme);
    _put(&b, ':');
  }
  if (url->host != NULL) {
    _puts(&b, "//");
    if (url->user != NULL || url->password != NULL) {
      if (url->user != NULL) {
        _put_escaped(&b, url->user, strlen(url->user), net_url_part_userinfo);
      }
      if (url->password != NULL) {
        _put(&b, ':');
        _put_escaped(&b, url->password, strlen(url->password),
                     net_url_part_userinfo);
      }
      _put(&b, '@');
    }
    _put_host(&b, url);
    if (path[0] != '\0' && path[0] != '/') {
      _put(&b, '/');
    }
  } else if (path[0] == '/' && path[1] == '/') {
    // Not to be read as an authority
    _puts(&b, "/.");
  } else if (url->scheme == NULL) {
    // Not to be read as a scheme
    const char *colon = strchr(path, ':');
    if (colon != NULL && memchr(path, '/', (size_t)(colon - path)) == NULL) {
      _puts(&b, "./");
    }
  }
  _put_raw(&b, path, net_url_part_path);
  if (url->query != NULL) {
    _put(&b, '?');
    _put_raw(&b, url->query, net_url_part_fragment);
  }
  if (url->fragment != NULL) {
    _put(&b, '#');
    _put_escaped(&b, url->fragment, strlen(url->fragment), net_url_part_fragment);
  }
  return _end(&b);
}

size_t net_url_to_host(const net_url_t *url, char *buf, size_t cap) {
  _builder_t b = {buf, cap, 0};
  if (url != NULL && url->host != NULL) {
    _put_host(&b, url);
  }
  return _end(&b);
}

size_t net_url_to_request(const net_url_t *url, char *buf, size_t cap) {
  _builder_t b = {buf, cap, 0};
  const char *path = (url != NULL && url->path != NULL) ? url->path : "";
  if (path[0] != '/') {
    _put(&b, '/');
  }
  _put_raw(&b, path, net_url_part_path);
  if (url != NULL && url->query != NULL) {
    _put(&b, '?');
    _put_raw(&b, url->query, net_url_part_fragment);
  }
  return _end(&b);
}

uint16_t net_url_port(const net_url_t *url) {
  static const struct {
    const char *scheme;
    uint16_t port;
  } defaults[] = {
      {"http", 80},   {"https", 443},  {"ws", 80},
      {"wss", 443},   {"mqtt", 1883},  {"mqtts", 8883},
  };
  if (url == NULL) {
    return 0;
  }
  if (url->port != 0 || url->scheme == NULL) {
    return url->port;
  }
  for (size_t i = 0; i < sizeof(defaults) / sizeof(defaults[0]); i++) {
    const char *a = url->scheme, *b = defaults[i].scheme;
    while (*a != '\0' && _lower(*a) == *b) {
      a++;
      b++;
    }
    if (*a == '\0' && *b == '\0') {
      return defaults[i].port;
    }
  }
  return 0;
}

size_t net_url_escape(const char *str, size_t len, net_url_part_t part, char *buf,
                      size_t cap) {
  _builder_t b = {buf, cap, 0};
  if (str != NULL) {
    _put_escaped(&b, str, len == 0 ? strlen(str) : len, part);
  }
  return _end(&b);
}

ptrdiff_t net_url_parse_escaped(const char *str, size_t len, net_url_part_t part,
                                char *out, size_t cap) {
  if (str == NULL) {
    return -1;
  }
  return _decode(str, len == 0 ? strlen(str) : len, part, out, cap);
}

bool net_url_resolve(const net_url_t *base, const char *ref, size_t len,
                     net_url_t *url, char *out, size_t cap) {
  if (base == NULL || ref == NULL || url == NULL) {
    return false;
  }
  _writer_t w = {out, cap, 0};
  net_url_t r;
  if (!_parse(ref, len == 0 ? strlen(ref) : len, &r, &w)) {
    return false;
  }

  // The reference's parts are in out, so its path can be changed in place
  net_url_t t = r;
  char *path = (char *)r.path;
  if (r.scheme == NULL) {
    if (r.host == NULL) {
      if (r.path == NULL) {
        // Only a query or fragment: the base's path, and its query if need be
        if (base->path != NULL &&
            (t.path = _write(&w, base->path, strlen(base->path), net_url_part_path,
                             true)) == NULL) {
          return false;
        }
        if (r.query == NULL && base->query != NULL &&
            (t.query = _write(&w, base->query, strlen(base->query),
                              net_url_part_query, true)) == NULL) {
          return false;
        }
      } else if (r.path[0] != '/') {
        // Relative: the base's path up to its last '/', put in front of the
        // reference's, which comes first in out as there's nothing before it
        const char *prefix = base->path != NULL ? base->path : "";
        size_t n = 0;
        if (base->host != NULL && prefix[0] == '\0') {
          prefix = "/";
          n = 1;
        } else if (strrchr(prefix, '/') != NULL) {
          n = (size_t)(strrchr(prefix, '/') - prefix) + 1;
        }
        if (w.cap - w.used < n) {
          return false;
        }
        if (n > 0) {
          memmove(out + n, out, w.used);
          memcpy(out, prefix, n);
        }
        w.used += n;
        path = out;
        t.path = out;
        t.query = r.query != NULL ? r.query + n : NULL;
        t.fragment = r.fragment != NULL ? r.fragment + n : NULL;
      }

      // The base's authority
      t.port = base->port;
      if ((base->user != NULL &&
           (t.user = _write(&w, base->user, strlen(base->user),
                            net_url_part_userinfo, true)) == NULL) ||
          (base->password != NULL &&
           (t.password = _write(&w, base->password, strlen(base->password),
                                net_url_part_userinfo, true)) == NULL) ||
          (base->host != NULL &&
           (t.host = _write(&w, base->host, strlen(base->host), net_url_part_host,
                            true)) == NULL)) {
        return false;
      }
    }
    if (base->scheme != NULL &&
        (t.scheme = _write(&w, base->scheme, strlen(base->scheme),
                           net_url_part_path, true)) == NULL) {
      return false;
    }
  }

  if (path != NULL) {
    _decode_unreserved(path);
    _remove_dots(path);
    if (path[0] == '\0') {
      t.path = NULL;
    }
  }
  *url = t;
  return true;
}

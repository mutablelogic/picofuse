#include <picofuse/net/http.h>
#include <picofuse/sys.h>
#include <string.h>

///////////////////////////////////////////////////////////////////////////////
// TYPES

// Writes a piece of a head, skipping what the stream's already taken, and
// stopping when it takes less than it's given
typedef struct {
  sys_iostream_t *s;
  size_t at;   // where in the piece the next byte is
  size_t done; // how much of it the stream has taken
  bool blocked;
  size_t n;
  char chunk[64];
} _emit_t;

enum { _phase_start = 0, _phase_headers };

///////////////////////////////////////////////////////////////////////////////
// CHARACTERS

static bool _is_tchar(char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
         (c != '\0' && strchr("!#$%&'*+-.^_`|~", c) != NULL);
}

static bool _is_token(const char *s, size_t n) {
  if (n == 0) {
    return false;
  }
  for (size_t i = 0; i < n; i++) {
    if (!_is_tchar(s[i])) {
      return false;
    }
  }
  return true;
}

// A value or reason: no control characters but a tab
static bool _is_text(const char *s, size_t n) {
  for (size_t i = 0; i < n; i++) {
    unsigned char c = (unsigned char)s[i];
    if ((c < 0x20 && c != '\t') || c == 0x7F) {
      return false;
    }
  }
  return true;
}

// A request's target: something, without spaces or control characters
static bool _is_target(const char *s, size_t n) {
  if (n == 0) {
    return false;
  }
  for (size_t i = 0; i < n; i++) {
    unsigned char c = (unsigned char)s[i];
    if (c <= 0x20 || c >= 0x7F) {
      return false;
    }
  }
  return true;
}

static const char *_reason(uint16_t status) {
  static const struct {
    uint16_t status;
    const char *reason;
  } reasons[] = {
      {100, "Continue"},
      {101, "Switching Protocols"},
      {200, "OK"},
      {201, "Created"},
      {202, "Accepted"},
      {204, "No Content"},
      {206, "Partial Content"},
      {301, "Moved Permanently"},
      {302, "Found"},
      {303, "See Other"},
      {304, "Not Modified"},
      {307, "Temporary Redirect"},
      {308, "Permanent Redirect"},
      {400, "Bad Request"},
      {401, "Unauthorized"},
      {403, "Forbidden"},
      {404, "Not Found"},
      {405, "Method Not Allowed"},
      {408, "Request Timeout"},
      {409, "Conflict"},
      {411, "Length Required"},
      {413, "Content Too Large"},
      {414, "URI Too Long"},
      {415, "Unsupported Media Type"},
      {429, "Too Many Requests"},
      {431, "Request Header Fields Too Large"},
      {500, "Internal Server Error"},
      {501, "Not Implemented"},
      {502, "Bad Gateway"},
      {503, "Service Unavailable"},
      {504, "Gateway Timeout"},
      {505, "HTTP Version Not Supported"},
  };
  for (size_t i = 0; i < sizeof(reasons) / sizeof(reasons[0]); i++) {
    if (reasons[i].status == status) {
      return reasons[i].reason;
    }
  }
  return "";
}

///////////////////////////////////////////////////////////////////////////////
// WRITING

static void _flush(_emit_t *e) {
  if (e->n > 0 && !e->blocked) {
    size_t n = sys_iostream_write(e->s, e->chunk, e->n);
    e->done += n;
    e->blocked = n < e->n;
  }
  e->n = 0;
}

static void _emit(_emit_t *e, const char *s) {
  for (; *s != '\0' && !e->blocked; s++, e->at++) {
    if (e->at < e->done) {
      continue;
    }
    e->chunk[e->n++] = *s;
    if (e->n == sizeof(e->chunk)) {
      _flush(e);
    }
  }
}

static _emit_t _begin(net_http_writer_t *w) {
  _emit_t e = {.s = w->s, .done = w->offset};
  return e;
}

// 1 if the stream's taken the whole piece, else 0, remembering how much it has
static int _finish(net_http_writer_t *w, _emit_t *e) {
  _flush(e);
  if (!e->blocked && e->done == e->at) {
    w->offset = 0;
    return 1;
  }
  w->offset = e->done;
  return 0;
}

static const char *_version(uint8_t version) {
  return version == 10 ? "HTTP/1.0" : "HTTP/1.1";
}

static bool _valid_version(uint8_t version) {
  return version == 0 || version == 10 || version == 11;
}

int net_http_write_request(net_http_writer_t *w, const char *method,
                           const char *target, uint8_t version) {
  if (w == NULL || w->s == NULL || method == NULL || target == NULL ||
      !_is_token(method, strlen(method)) || !_is_target(target, strlen(target)) ||
      !_valid_version(version)) {
    return -1;
  }
  _emit_t e = _begin(w);
  _emit(&e, method);
  _emit(&e, " ");
  _emit(&e, target);
  _emit(&e, " ");
  _emit(&e, _version(version));
  _emit(&e, "\r\n");
  return _finish(w, &e);
}

int net_http_write_response(net_http_writer_t *w, uint8_t version, uint16_t status,
                            const char *reason) {
  if (w == NULL || w->s == NULL || status < 100 || status > 999 ||
      (reason != NULL && !_is_text(reason, strlen(reason))) ||
      !_valid_version(version)) {
    return -1;
  }
  char digits[5] = {(char)('0' + status / 100), (char)('0' + status / 10 % 10),
                    (char)('0' + status % 10), ' ', '\0'};
  _emit_t e = _begin(w);
  _emit(&e, _version(version));
  _emit(&e, " ");
  _emit(&e, digits);
  _emit(&e, reason != NULL ? reason : _reason(status));
  _emit(&e, "\r\n");
  return _finish(w, &e);
}

int net_http_write_header(net_http_writer_t *w, const char *key, const char *value) {
  if (w == NULL || w->s == NULL || key == NULL || value == NULL ||
      !_is_token(key, strlen(key)) || !_is_text(value, strlen(value))) {
    return -1;
  }
  _emit_t e = _begin(w);
  _emit(&e, key);
  _emit(&e, ": ");
  _emit(&e, value);
  _emit(&e, "\r\n");
  return _finish(w, &e);
}

int net_http_write_end(net_http_writer_t *w) {
  if (w == NULL || w->s == NULL) {
    return -1;
  }
  _emit_t e = _begin(w);
  _emit(&e, "\r\n");
  return _finish(w, &e);
}

///////////////////////////////////////////////////////////////////////////////
// READING

// "HTTP/1.0" or "HTTP/1.1": the version, or 0 if it isn't
static uint8_t _parse_version(const char *s, size_t n) {
  if (n != 8 || memcmp(s, "HTTP/1.", 7) != 0 || (s[7] != '0' && s[7] != '1')) {
    return 0;
  }
  return (uint8_t)(10 + (s[7] - '0'));
}

// METHOD SP target SP HTTP/1.x
static bool _request_line(net_http_reader_t *r, char *line, size_t n) {
  char *sp1 = memchr(line, ' ', n);
  char *sp2 = sp1 != NULL ? memchr(sp1 + 1, ' ', n - (size_t)(sp1 + 1 - line)) : NULL;
  if (sp2 == NULL || r->request == NULL || !_is_token(line, (size_t)(sp1 - line)) ||
      !_is_target(sp1 + 1, (size_t)(sp2 - sp1 - 1))) {
    return false;
  }
  uint8_t version = _parse_version(sp2 + 1, n - (size_t)(sp2 + 1 - line));
  if (version == 0) {
    return false;
  }
  *sp1 = '\0';
  *sp2 = '\0';
  return r->request(r, line, sp1 + 1, version);
}

// HTTP/1.x SP status [SP reason]
static bool _response_line(net_http_reader_t *r, char *line, size_t n) {
  uint8_t version = _parse_version(line, n < 8 ? n : 8);
  if (version == 0 || r->response == NULL || n < 12 || line[8] != ' ' ||
      (n > 12 && line[12] != ' ')) {
    return false;
  }
  char *status = line + 9;
  for (int i = 0; i < 3; i++) {
    if (status[i] < '0' || status[i] > '9') {
      return false;
    }
  }
  uint16_t code =
      (uint16_t)((status[0] - '0') * 100 + (status[1] - '0') * 10 + (status[2] - '0'));
  const char *reason = n > 12 ? line + 13 : line + n;
  if (code < 100 || !_is_text(reason, (size_t)(line + n - reason))) {
    return false;
  }
  return r->response(r, version, code, reason);
}

// Key: value, the value without spaces around it
static bool _header_line(net_http_reader_t *r, char *line, size_t n) {
  char *colon = memchr(line, ':', n);
  if (colon == NULL || !_is_token(line, (size_t)(colon - line))) {
    return false;
  }
  char *value = colon + 1, *end = line + n;
  while (value < end && (*value == ' ' || *value == '\t')) {
    value++;
  }
  while (end > value && (end[-1] == ' ' || end[-1] == '\t')) {
    end--;
  }
  if (!_is_text(value, (size_t)(end - value))) {
    return false;
  }
  *colon = '\0';
  *end = '\0';
  return r->header == NULL || r->header(r, line, value);
}

static int _fail(net_http_reader_t *r) {
  r->len = 0;
  r->phase = _phase_start;
  r->cr = false;
  return -1;
}

int net_http_read(net_http_reader_t *r) {
  if (r == NULL || r->s == NULL || r->line == NULL || r->cap == 0) {
    return -1;
  }
  for (;;) {
    // At the end, read once more: what arrived just before it did may be
    // there now, as a socket's receiving can end between the two
    char c;
    if (sys_iostream_read(r->s, &c, 1) == 0 &&
        (!sys_iostream_eof(r->s) || sys_iostream_read(r->s, &c, 1) == 0)) {
      return sys_iostream_eof(r->s) ? _fail(r) : 0;
    }
    if (c != '\n') {
      // A CR only before an LF, and room for the byte and the line's NUL
      if (c == '\0' || r->cr || (c != '\r' && r->len + 1 >= r->cap)) {
        return _fail(r);
      }
      if (c == '\r') {
        r->cr = true;
      } else {
        r->line[r->len++] = c;
      }
      continue;
    }

    // A line
    char *line = r->line;
    size_t n = r->len;
    line[n] = '\0';
    r->len = 0;
    r->cr = false;
    if (r->phase == _phase_start) {
      // Empty lines before the start line are skipped
      if (n == 0) {
        continue;
      }
      bool ok = (n >= 5 && memcmp(line, "HTTP/", 5) == 0) ? _response_line(r, line, n)
                                                          : _request_line(r, line, n);
      if (!ok) {
        return _fail(r);
      }
      r->phase = _phase_headers;
    } else if (n == 0) {
      r->phase = _phase_start;
      return 1;
    } else if (line[0] == ' ' || line[0] == '\t' || !_header_line(r, line, n)) {
      // Folded lines are obsolete, and refused
      return _fail(r);
    }
  }
}

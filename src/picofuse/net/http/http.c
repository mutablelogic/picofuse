#include <picofuse/net/http.h>
#include <picofuse/sys.h>
#include <string.h>

///////////////////////////////////////////////////////////////////////////////
// TYPES

// Headers as "key\0value\0" pairs from start to len, and, once a head's been
// read, its start line before them
struct net_http_header_t {
  size_t cap;
  size_t len;     // what's in buf
  size_t start;   // where the pairs start
  size_t written; // how much of a head the stream has taken
  uint8_t phase;  // reading: _phase_idle, _phase_start or _phase_headers
  size_t line;    // reading: where the line being read starts
  size_t field[2]; // reading: the start line's strings, as offsets
  uint16_t status; // reading: a response's status
  uint8_t version; // reading: the version
  bool cr;         // reading: a CR's been read, so the next byte must be LF
  char buf[];
};

enum { _phase_idle = 0, _phase_start, _phase_headers };

// Writes a head in pieces, skipping what a stream's already taken, and
// stopping when it takes less than it's given
typedef struct {
  sys_iostream_t *s;
  size_t at;   // where in the head the next byte is
  size_t done; // how much the stream has taken
  bool blocked;
  size_t n;
  char chunk[64];
} _emit_t;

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

static bool _equal_fold(const char *a, const char *b) {
  for (; *a != '\0' && *b != '\0'; a++, b++) {
    char x = (*a >= 'A' && *a <= 'Z') ? (char)(*a - 'A' + 'a') : *a;
    char y = (*b >= 'A' && *b <= 'Z') ? (char)(*b - 'A' + 'a') : *b;
    if (x != y) {
      return false;
    }
  }
  return *a == *b;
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
// HEADERS

static net_http_header_t *_init(size_t cap) {
  if (cap > SIZE_MAX - sizeof(net_http_header_t)) {
    return NULL;
  }
  net_http_header_t *h = sys_malloc(sizeof(net_http_header_t) + cap);
  if (h != NULL) {
    memset(h, 0, sizeof(*h));
    h->cap = cap;
  }
  return h;
}

static void _reset(net_http_header_t *h) {
  if (h != NULL) {
    size_t cap = h->cap;
    memset(h, 0, sizeof(*h));
    h->cap = cap;
  }
}

static bool _add(net_http_header_t *h, const char *key, const char *value) {
  if (h == NULL || key == NULL || value == NULL || h->phase != _phase_idle) {
    return false;
  }
  size_t k = strlen(key), v = strlen(value);
  if (!_is_token(key, k) || !_is_text(value, v) || h->cap - h->len < k + v + 2) {
    return false;
  }
  memcpy(h->buf + h->len, key, k + 1);
  memcpy(h->buf + h->len + k + 1, value, v + 1);
  h->len += k + v + 2;
  return true;
}

// The next header after *key, or the first if it's NULL, whose key is name,
// ignoring case, or any if name is NULL: its value, or NULL if there's none
static const char *_header(const net_http_header_t *h, const char *name,
                           const char **key) {
  if (h == NULL || key == NULL) {
    return NULL;
  }
  // While a head's being read, only the lines read whole
  size_t end = h->phase == _phase_idle ? h->len : h->line;
  size_t at = h->start;
  if (*key != NULL) {
    const char *v = *key + strlen(*key) + 1;
    at = (size_t)(v + strlen(v) + 1 - h->buf);
  }
  while (at < end) {
    const char *k = h->buf + at;
    const char *v = k + strlen(k) + 1;
    if (name == NULL || _equal_fold(k, name)) {
      *key = k;
      return v;
    }
    at = (size_t)(v + strlen(v) + 1 - h->buf);
  }
  return NULL;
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

static void _emit(_emit_t *e, const char *s, size_t n) {
  for (size_t i = 0; i < n && !e->blocked; i++, e->at++) {
    if (e->at < e->done) {
      continue;
    }
    e->chunk[e->n++] = s[i];
    if (e->n == sizeof(e->chunk)) {
      _flush(e);
    }
  }
}

static void _emit_str(_emit_t *e, const char *s) { _emit(e, s, strlen(s)); }

static void _emit_version(_emit_t *e, uint8_t version) {
  _emit_str(e, version == 10 ? "HTTP/1.0" : "HTTP/1.1");
}

// The headers and the blank line, then 1 if the stream's taken it all
static int _emit_end(_emit_t *e, net_http_header_t *h) {
  const char *k = NULL, *v;
  while ((v = _header(h, NULL, &k)) != NULL) {
    _emit_str(e, k);
    _emit_str(e, ": ");
    _emit_str(e, v);
    _emit_str(e, "\r\n");
  }
  _emit_str(e, "\r\n");
  _flush(e);
  if (!e->blocked && e->done == e->at) {
    h->written = 0;
    return 1;
  }
  h->written = e->done;
  return 0;
}

///////////////////////////////////////////////////////////////////////////////
// READING

// The start line, in place: true if it's well-formed
static bool _start_line(net_http_header_t *h, char *line, size_t n, bool request) {
  size_t base = (size_t)(line - h->buf);
  char *sp1 = memchr(line, ' ', n);
  if (sp1 == NULL) {
    return false;
  }
  if (request) {
    // METHOD SP target SP HTTP/1.x
    char *sp2 = memchr(sp1 + 1, ' ', n - (size_t)(sp1 + 1 - line));
    if (sp2 == NULL || !_is_token(line, (size_t)(sp1 - line)) ||
        !_is_target(sp1 + 1, (size_t)(sp2 - sp1 - 1))) {
      return false;
    }
    char *version = sp2 + 1;
    size_t vn = n - (size_t)(version - line);
    if (vn != 8 || memcmp(version, "HTTP/1.", 7) != 0 ||
        (version[7] != '0' && version[7] != '1')) {
      return false;
    }
    h->version = (uint8_t)(10 + (version[7] - '0'));
    *sp1 = '\0';
    *sp2 = '\0';
    h->field[0] = base;
    h->field[1] = base + (size_t)(sp1 + 1 - line);
    return true;
  }

  // HTTP/1.x SP status [SP reason]
  if (sp1 - line != 8 || memcmp(line, "HTTP/1.", 7) != 0 ||
      (line[7] != '0' && line[7] != '1')) {
    return false;
  }
  h->version = (uint8_t)(10 + (line[7] - '0'));
  char *status = sp1 + 1;
  size_t rest = n - (size_t)(status - line);
  if (rest < 3 || (rest > 3 && status[3] != ' ')) {
    return false;
  }
  for (int i = 0; i < 3; i++) {
    if (status[i] < '0' || status[i] > '9') {
      return false;
    }
  }
  h->status = (uint16_t)((status[0] - '0') * 100 + (status[1] - '0') * 10 +
                         (status[2] - '0'));
  if (h->status < 100) {
    return false;
  }
  char *reason = rest > 3 ? status + 4 : status + 3;
  if (!_is_text(reason, (size_t)(line + n - reason))) {
    return false;
  }
  h->field[0] = base + (size_t)(reason - line);
  return true;
}

// A header line, in place, as a pair: true if it's well-formed
static bool _header_line(net_http_header_t *h, char *line, size_t n) {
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
  // As a pair, it can be a byte longer than the line, with no space after ':'
  size_t vn = (size_t)(end - value);
  if (!_is_text(value, vn) || (size_t)(colon + 2 + vn - h->buf) > h->cap) {
    return false;
  }
  *colon = '\0';
  memmove(colon + 1, value, vn);
  colon[1 + vn] = '\0';
  h->len = (size_t)(colon + 2 + vn - h->buf);
  return true;
}

// Read what's arrived of a head: 1 at its blank line, 0 for more, -1 if not
static int _read(sys_iostream_t *s, net_http_header_t *h, bool request) {
  if (s == NULL || h == NULL) {
    return -1;
  }
  if (h->phase == _phase_idle) {
    _reset(h);
    h->phase = _phase_start;
  }
  for (;;) {
    char c;
    if (sys_iostream_read(s, &c, 1) == 0) {
      if (sys_iostream_eof(s)) {
        _reset(h);
        return -1;
      }
      return 0;
    }
    if (c != '\n') {
      // A CR only before an LF, and room for the rest - each line's stored
      // without its CR or LF, so a head fits in exactly what it's stored as
      if (c == '\0' || h->cr || (c != '\r' && h->len >= h->cap)) {
        _reset(h);
        return -1;
      }
      if (c == '\r') {
        h->cr = true;
      } else {
        h->buf[h->len++] = c;
      }
      continue;
    }

    // A line
    h->cr = false;
    char *line = h->buf + h->line;
    size_t n = h->len - h->line;
    if (h->phase == _phase_start) {
      if (n == 0) {
        // Empty lines before the start line are skipped
        continue;
      }
      // It ends with a NUL
      if (h->len >= h->cap || !_start_line(h, line, n, request)) {
        _reset(h);
        return -1;
      }
      h->buf[h->len++] = '\0';
      h->start = h->len;
      h->phase = _phase_headers;
    } else if (n == 0) {
      h->phase = _phase_idle;
      h->line = 0;
      return 1;
    } else if (line[0] == ' ' || line[0] == '\t' || !_header_line(h, line, n)) {
      // Continuation lines are obsolete, and refused
      _reset(h);
      return -1;
    }
    h->line = h->len;
  }
}

///////////////////////////////////////////////////////////////////////////////
// REQUESTS

bool net_http_request_init(net_http_request_t *req, size_t cap) {
  if (req == NULL) {
    return false;
  }
  req->headers = _init(cap);
  return req->headers != NULL;
}

void net_http_request_deinit(net_http_request_t *req) {
  if (req != NULL) {
    sys_free(req->headers);
    req->headers = NULL;
  }
}

void net_http_request_reset(net_http_request_t *req) {
  if (req != NULL) {
    req->method = NULL;
    req->target = NULL;
    req->version = 0;
    _reset(req->headers);
  }
}

bool net_http_request_add_header(net_http_request_t *req, const char *key,
                                 const char *value) {
  return req != NULL && _add(req->headers, key, value);
}

const char *net_http_request_header_iter(const net_http_request_t *req,
                                         const char *name, const char **key) {
  return req != NULL ? _header(req->headers, name, key) : NULL;
}

int net_http_request_write(sys_iostream_t *s, net_http_request_t *req) {
  if (s == NULL || req == NULL || req->headers == NULL || req->method == NULL ||
      req->target == NULL || !_is_token(req->method, strlen(req->method)) ||
      !_is_target(req->target, strlen(req->target)) ||
      (req->version != 0 && req->version != 10 && req->version != 11)) {
    return -1;
  }
  _emit_t e = {.s = s, .done = req->headers->written};
  _emit_str(&e, req->method);
  _emit_str(&e, " ");
  _emit_str(&e, req->target);
  _emit_str(&e, " ");
  _emit_version(&e, req->version);
  _emit_str(&e, "\r\n");
  return _emit_end(&e, req->headers);
}

int net_http_request_read(sys_iostream_t *s, net_http_request_t *req) {
  if (req == NULL) {
    return -1;
  }
  int r = _read(s, req->headers, true);
  if (r == 1) {
    req->method = req->headers->buf + req->headers->field[0];
    req->target = req->headers->buf + req->headers->field[1];
    req->version = req->headers->version;
  }
  return r;
}

///////////////////////////////////////////////////////////////////////////////
// RESPONSES

bool net_http_response_init(net_http_response_t *resp, size_t cap) {
  if (resp == NULL) {
    return false;
  }
  resp->headers = _init(cap);
  return resp->headers != NULL;
}

void net_http_response_deinit(net_http_response_t *resp) {
  if (resp != NULL) {
    sys_free(resp->headers);
    resp->headers = NULL;
  }
}

void net_http_response_reset(net_http_response_t *resp) {
  if (resp != NULL) {
    resp->version = 0;
    resp->status = 0;
    resp->reason = NULL;
    _reset(resp->headers);
  }
}

bool net_http_response_add_header(net_http_response_t *resp, const char *key,
                                  const char *value) {
  return resp != NULL && _add(resp->headers, key, value);
}

const char *net_http_response_header_iter(const net_http_response_t *resp,
                                          const char *name, const char **key) {
  return resp != NULL ? _header(resp->headers, name, key) : NULL;
}

int net_http_response_write(sys_iostream_t *s, net_http_response_t *resp) {
  if (s == NULL || resp == NULL || resp->headers == NULL || resp->status < 100 ||
      resp->status > 999 ||
      (resp->reason != NULL && !_is_text(resp->reason, strlen(resp->reason))) ||
      (resp->version != 0 && resp->version != 10 && resp->version != 11)) {
    return -1;
  }
  char status[5] = {(char)('0' + resp->status / 100),
                    (char)('0' + resp->status / 10 % 10),
                    (char)('0' + resp->status % 10), ' ', '\0'};
  _emit_t e = {.s = s, .done = resp->headers->written};
  _emit_version(&e, resp->version);
  _emit_str(&e, " ");
  _emit_str(&e, status);
  _emit_str(&e, resp->reason != NULL ? resp->reason : _reason(resp->status));
  _emit_str(&e, "\r\n");
  return _emit_end(&e, resp->headers);
}

int net_http_response_read(sys_iostream_t *s, net_http_response_t *resp) {
  if (resp == NULL) {
    return -1;
  }
  int r = _read(s, resp->headers, false);
  if (r == 1) {
    resp->version = resp->headers->version;
    resp->status = resp->headers->status;
    resp->reason = resp->headers->buf + resp->headers->field[0];
  }
  return r;
}

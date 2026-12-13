#include <picofuse/net.h>
#include <picofuse/sys.h>
#include <test/test.h>

// HTTP heads, written to and read from string streams, whole and a few bytes
// at a time - pure logic, so it runs the same on every platform.

///////////////////////////////////////////////////////////////////////////////
// WRITING

// Write a whole head through streams which take at most 'step' bytes each,
// into out, and return how many calls it took
static int _write_steps(size_t step, char *out, size_t cap) {
  static const char *headers[][2] = {
      {"Host", "example.com"}, {"Accept", "*/*"}, {"Accept", "text/plain"}};
  net_http_writer_t w = {0};
  size_t len = 0, piece = 0;
  int calls = 0;
  out[0] = '\0';
  while (piece < 5) {
    char buf[64];
    test_assert(step + 1 <= sizeof(buf));
    w.s = sys_string_open(buf, step + 1);
    test_assert(w.s != NULL);
    int r;
    if (piece == 0) {
      r = net_http_write_request(&w, "GET", "/a%20b?x=1", 0);
    } else if (piece < 4) {
      r = net_http_write_header(&w, headers[piece - 1][0], headers[piece - 1][1]);
    } else {
      r = net_http_write_end(&w);
    }
    sys_iostream_close(w.s);
    calls++;
    size_t n = strlen(buf);
    test_assert(len + n < cap);
    memcpy(out + len, buf, n + 1);
    len += n;
    test_assert(r >= 0);
    piece += (size_t)r;
  }
  return calls;
}

///////////////////////////////////////////////////////////////////////////////
// READING

// What a reader's callbacks saw
typedef struct {
  char method[16], target[64], reason[32];
  uint8_t version;
  uint16_t status;
  char headers[256]; // "key=value;" each
  bool refuse;       // refuse the next header
} _seen_t;

static bool _on_request(net_http_reader_t *r, const char *method, char *target,
                        uint8_t version) {
  _seen_t *seen = r->userdata;
  sys_sprintf(seen->method, sizeof(seen->method), "%s", method);
  sys_sprintf(seen->target, sizeof(seen->target), "%s", target);
  seen->version = version;
  return true;
}

static bool _on_response(net_http_reader_t *r, uint8_t version, uint16_t status,
                         const char *reason) {
  _seen_t *seen = r->userdata;
  seen->version = version;
  seen->status = status;
  sys_sprintf(seen->reason, sizeof(seen->reason), "%s", reason);
  return true;
}

static bool _on_header(net_http_reader_t *r, const char *key, const char *value) {
  _seen_t *seen = r->userdata;
  size_t n = strlen(seen->headers);
  sys_sprintf(seen->headers + n, sizeof(seen->headers) - n, "%s=%s;", key, value);
  return !seen->refuse;
}

// Read a head from text in pieces of 'step' bytes, and return the last result
static int _read_steps(net_http_reader_t *r, const char *text, size_t step) {
  size_t len = strlen(text);
  int result = 0;
  for (size_t at = 0; at < len && result == 0; at += step) {
    char piece[64];
    size_t n = len - at < step ? len - at : step;
    memcpy(piece, text + at, n);
    piece[n] = '\0';
    r->s = sys_string_read(piece);
    test_assert(r->s != NULL);
    result = net_http_read(r);
    sys_iostream_close(r->s);
  }
  return result;
}

static int _read_text(net_http_reader_t *r, const char *text) {
  return _read_steps(r, text, 63);
}

test_main_sys(0) {
  char out[512];

  // A request, written whole, and a few bytes at a time, which takes as many
  // calls as it should: each piece's length over step, rounded up
  const char *want_req = "GET /a%20b?x=1 HTTP/1.1\r\n"
                         "Host: example.com\r\n"
                         "Accept: */*\r\n"
                         "Accept: text/plain\r\n"
                         "\r\n";
  const size_t lengths[] = {25, 19, 13, 20, 2};
  for (size_t step = 1; step <= 63; step += 6) {
    int calls = _write_steps(step, out, sizeof(out));
    test_assert_strequal(out, want_req);
    size_t want = 0;
    for (size_t i = 0; i < 5; i++) {
      want += (lengths[i] + step - 1) / step;
    }
    test_assert((size_t)calls == want);
  }

  // A response, with the usual reason, one of its own, and none
  sys_iostream_t *s = sys_string_open(out, sizeof(out));
  net_http_writer_t w = {.s = s};
  test_assert(net_http_write_response(&w, 0, 404, NULL) == 1);
  test_assert(net_http_write_response(&w, 10, 200, "Fine") == 1);
  test_assert(net_http_write_response(&w, 11, 299, NULL) == 1);
  sys_iostream_close(s);
  test_assert_strequal(out, "HTTP/1.1 404 Not Found\r\n"
                            "HTTP/1.0 200 Fine\r\n"
                            "HTTP/1.1 299 \r\n");

  // What can't be written, before anything is
  s = sys_string_open(out, sizeof(out));
  w.s = s;
  test_assert(net_http_write_request(&w, "G T", "/", 0) == -1);
  test_assert(net_http_write_request(&w, "GET", "/a b", 0) == -1);
  test_assert(net_http_write_request(&w, "GET", "", 0) == -1);
  test_assert(net_http_write_request(&w, "GET", "/", 20) == -1);
  test_assert(net_http_write_response(&w, 0, 99, NULL) == -1);
  test_assert(net_http_write_response(&w, 0, 1000, NULL) == -1);
  test_assert(net_http_write_response(&w, 0, 200, "Bad\r\n") == -1);
  test_assert(net_http_write_header(&w, "Bad Key", "v") == -1);
  test_assert(net_http_write_header(&w, "", "v") == -1);
  test_assert(net_http_write_header(&w, "X", "a\r\nInjected: yes") == -1);
  test_assert_strequal(out, "");
  test_assert(net_http_write_header(&w, "X", "a\tb") == 1);
  sys_iostream_close(s);
  test_assert_strequal(out, "X: a\tb\r\n");

  // A request, read whole: empty lines first, spaces around a value, an empty
  // value, a bare LF, repeats, and the body left in the stream
  char line[64];
  _seen_t seen = {0};
  net_http_reader_t reader = {.line = line,
                              .cap = sizeof(line),
                              .request = _on_request,
                              .header = _on_header,
                              .userdata = &seen};
  const char *text = "\r\nPOST /form?a=1 HTTP/1.0\r\n"
                     "Host: h\r\n"
                     "X-Spaced: \t spaced value \t\r\n"
                     "Empty:\r\n"
                     "x-spaced: two\n"
                     "\r\n"
                     "BODY";
  const char *want_headers = "Host=h;X-Spaced=spaced value;Empty=;x-spaced=two;";
  reader.s = sys_string_read(text);
  test_assert(net_http_read(&reader) == 1);
  char body[8] = {0};
  test_assert(sys_iostream_read(reader.s, body, sizeof(body) - 1) == 4);
  test_assert_strequal(body, "BODY");
  sys_iostream_close(reader.s);
  test_assert_strequal(seen.method, "POST");
  test_assert_strequal(seen.target, "/form?a=1");
  test_assert(seen.version == 10);
  test_assert_strequal(seen.headers, want_headers);

  // The same, a few bytes at a time, and again with the same reader
  for (size_t step = 1; step <= 13; step += 4) {
    memset(&seen, 0, sizeof(seen));
    test_assert(_read_steps(&reader, text, step) == 1);
    test_assert_strequal(seen.target, "/form?a=1");
    test_assert_strequal(seen.headers, want_headers);
  }

  // Not there yet: a string stream's end isn't the end of the connection
  memset(&seen, 0, sizeof(seen));
  test_assert(_read_text(&reader, "GET / HTTP/1.1\r\nHost: h\r") == 0);
  test_assert_strequal(seen.headers, "");
  test_assert(_read_text(&reader, "\n\r\n") == 1);
  test_assert_strequal(seen.method, "GET");
  test_assert_strequal(seen.headers, "Host=h;");

  // Without a header callback, headers are skipped
  reader.header = NULL;
  memset(&seen, 0, sizeof(seen));
  test_assert(_read_text(&reader, "GET /x HTTP/1.1\r\nHost: h\r\n\r\n") == 1);
  test_assert_strequal(seen.target, "/x");
  test_assert_strequal(seen.headers, "");
  reader.header = _on_header;

  // Malformed, a response to a server, and a CR alone, and the reader can be
  // used again after each
  const char *bad[] = {
      "GET / HTTP/2.0\r\n\r\n",
      "GET /a b HTTP/1.1\r\n\r\n",
      "GET  / HTTP/1.1\r\n\r\n",
      "G@T / HTTP/1.1\r\n\r\n",
      "GET / HTTP/1.1\r\nNoColon\r\n\r\n",
      "GET / HTTP/1.1\r\nKey : v\r\n\r\n",
      "GET / HTTP/1.1\r\nK: v\r\n folded\r\n\r\n",
      "GET / HTTP/1.1\r\nK: a\rb\r\n\r\n",
      "HTTP/1.1 200 OK\r\n\r\n",
  };
  for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
    test_assert(_read_text(&reader, bad[i]) == -1);
    test_assert(_read_text(&reader, "GET / HTTP/1.1\r\n\r\n") == 1);
  }

  // A refused header
  seen.refuse = true;
  test_assert(_read_text(&reader, "GET / HTTP/1.1\r\nK: v\r\n\r\n") == -1);
  seen.refuse = false;

  // Lines which exactly fit, with CRLF or LF, and one byte more
  char small[16];
  net_http_reader_t tight = {.line = small,
                             .cap = sizeof(small),
                             .request = _on_request,
                             .header = _on_header,
                             .userdata = &seen};
  test_assert(_read_text(&tight, "GET / HTTP/1.0\r\nKey: 0123456789\r\n\r\n") == 1);
  test_assert(_read_text(&tight, "GET /a HTTP/1.0\n\n") == 1);
  test_assert(_read_text(&tight, "GET /ab HTTP/1.0\r\n\r\n") == -1);
  test_assert(_read_text(&tight, "GET / HTTP/1.0\r\nKey: 01234567890\r\n\r\n") == -1);

  // The target, parsed as a URL in place
  memset(&seen, 0, sizeof(seen));
  test_assert(_read_text(&reader, "GET /a%2Fb/c?k=v HTTP/1.1\r\n\r\n") == 1);
  net_url_t url;
  test_assert(net_url_parse(seen.target, 0, &url, seen.target, sizeof(seen.target)));
  test_assert_strequal(url.path, "/a%2Fb/c");
  test_assert_strequal(url.query, "k=v");

  // Responses, to a client
  net_http_reader_t client = {.line = line,
                              .cap = sizeof(line),
                              .response = _on_response,
                              .header = _on_header,
                              .userdata = &seen};
  memset(&seen, 0, sizeof(seen));
  test_assert(
      _read_steps(&client, "HTTP/1.0 301 Moved Permanently\r\nLocation: /there\r\n\r\n",
                  7) == 1);
  test_assert(seen.version == 10 && seen.status == 301);
  test_assert_strequal(seen.reason, "Moved Permanently");
  test_assert_strequal(seen.headers, "Location=/there;");
  memset(&seen, 0, sizeof(seen));
  test_assert(_read_text(&client, "HTTP/1.1 204\r\n\r\n") == 1);
  test_assert(seen.status == 204);
  test_assert_strequal(seen.reason, "");
  test_assert(_read_text(&client, "HTTP/1.1 20 OK\r\n\r\n") == -1);
  test_assert(_read_text(&client, "HTTP/1.1 2000 OK\r\n\r\n") == -1);
  test_assert(_read_text(&client, "HTTP/1.1 099 OK\r\n\r\n") == -1);
  test_assert(_read_text(&client, "GET / HTTP/1.1\r\n\r\n") == -1);

  // A head written, then read back
  s = sys_string_open(out, sizeof(out));
  w.s = s;
  test_assert(net_http_write_response(&w, 0, 200, NULL) == 1);
  test_assert(net_http_write_header(&w, "Content-Length", "0") == 1);
  test_assert(net_http_write_end(&w) == 1);
  sys_iostream_close(s);
  memset(&seen, 0, sizeof(seen));
  test_assert(_read_text(&client, out) == 1);
  test_assert(seen.status == 200);
  test_assert_strequal(seen.reason, "OK");
  test_assert_strequal(seen.headers, "Content-Length=0;");
}

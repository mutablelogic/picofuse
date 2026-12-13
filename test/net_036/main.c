#include <picofuse/net.h>
#include <picofuse/sys.h>
#include <test/test.h>

// HTTP heads, written to and read from string streams, whole and a few bytes
// at a time - pure logic, so it runs the same on every platform.

// A header's first value, or NULL
static const char *_req_header(const net_http_request_t *req, const char *name) {
  const char *key = NULL;
  return net_http_request_header_iter(req, name, &key);
}

static const char *_resp_header(const net_http_response_t *resp, const char *name) {
  const char *key = NULL;
  return net_http_response_header_iter(resp, name, &key);
}

// Write a request or response through streams which take at most 'step'
// bytes each, into out, and return how many calls it took
static int _write_steps(bool request, void *head, size_t step, char *out, size_t cap) {
  size_t len = 0;
  int calls = 0;
  for (;;) {
    char piece[64];
    test_assert(step + 1 <= sizeof(piece));
    sys_iostream_t *s = sys_string_open(piece, step + 1);
    test_assert(s != NULL);
    int r = request ? net_http_request_write(s, head) : net_http_response_write(s, head);
    sys_iostream_close(s);
    calls++;
    size_t n = strlen(piece);
    test_assert(len + n < cap);
    memcpy(out + len, piece, n);
    len += n;
    out[len] = '\0';
    test_assert(r >= 0);
    if (r == 1) {
      return calls;
    }
  }
}

// Read a request or response from text in pieces of 'step' bytes, and return
// the last result
static int _read_steps(bool request, void *head, const char *text, size_t step) {
  size_t len = strlen(text);
  int r = 0;
  for (size_t at = 0; at < len && r == 0; at += step) {
    char piece[64];
    size_t n = len - at < step ? len - at : step;
    memcpy(piece, text + at, n);
    piece[n] = '\0';
    sys_iostream_t *s = sys_string_read(piece);
    test_assert(s != NULL);
    r = request ? net_http_request_read(s, head) : net_http_response_read(s, head);
    sys_iostream_close(s);
  }
  return r;
}

test_main_sys(0) {
  char out[512];

  // A request, written whole
  net_http_request_t req = {.method = "GET", .target = "/a%20b?x=1"};
  test_assert(net_http_request_init(&req, 256));
  test_assert(net_http_request_add_header(&req, "Host", "example.com"));
  test_assert(net_http_request_add_header(&req, "Accept", "*/*"));
  test_assert(net_http_request_add_header(&req, "Accept", "text/plain"));
  const char *want_req = "GET /a%20b?x=1 HTTP/1.1\r\n"
                         "Host: example.com\r\n"
                         "Accept: */*\r\n"
                         "Accept: text/plain\r\n"
                         "\r\n";
  sys_iostream_t *s = sys_string_open(out, sizeof(out));
  test_assert(net_http_request_write(s, &req) == 1);
  sys_iostream_close(s);
  test_assert_strequal(out, want_req);

  // Again, a few bytes at a time, which takes as many calls as it should
  for (size_t step = 1; step <= 20; step += 6) {
    int calls = _write_steps(true, &req, step, out, sizeof(out));
    test_assert_strequal(out, want_req);
    test_assert((size_t)calls == (strlen(want_req) + step - 1) / step);
  }

  // Headers: case, repeats, order
  test_assert_strequal(_req_header(&req, "host"), "example.com");
  test_assert_strequal(_req_header(&req, "ACCEPT"), "*/*");
  test_assert(_req_header(&req, "Missing") == NULL);
  size_t count = 0;
  const char *key = NULL, *value, *last_value = NULL;
  while ((value = net_http_request_header_iter(&req, NULL, &key)) != NULL) {
    last_value = value;
    count++;
  }
  test_assert(count == 3);
  test_assert_strequal(key, "Accept");
  test_assert_strequal(last_value, "text/plain");

  // A repeated header, and no more: key and value left as they were
  key = NULL;
  test_assert_strequal(net_http_request_header_iter(&req, "accept", &key), "*/*");
  test_assert_strequal(net_http_request_header_iter(&req, "accept", &key), "text/plain");
  const char *last = key;
  test_assert(net_http_request_header_iter(&req, "accept", &key) == NULL);
  test_assert(key == last);
  key = NULL;
  test_assert_strequal(net_http_request_header_iter(&req, "host", &key), "example.com");
  test_assert_strequal(key, "Host");

  // What can't be written
  test_assert(!net_http_request_add_header(&req, "Bad Key", "v"));
  test_assert(!net_http_request_add_header(&req, "", "v"));
  test_assert(!net_http_request_add_header(&req, "X", "a\r\nInjected: yes"));
  test_assert(net_http_request_add_header(&req, "X", "a\tb"));
  req.method = "G T";
  s = sys_string_open(out, sizeof(out));
  test_assert(net_http_request_write(s, &req) == -1);
  req.method = "GET";
  req.target = "/a b";
  test_assert(net_http_request_write(s, &req) == -1);
  req.target = "/";
  req.version = 20;
  test_assert(net_http_request_write(s, &req) == -1);
  sys_iostream_close(s);

  // Full
  net_http_request_t small = {0};
  test_assert(net_http_request_init(&small, 8));
  test_assert(net_http_request_add_header(&small, "A", "bcde"));
  test_assert(!net_http_request_add_header(&small, "F", ""));
  net_http_request_deinit(&small);
  test_assert(small.headers == NULL);
  net_http_request_deinit(&small);

  // A request, read whole: empty lines first, OWS, an empty value, a bare LF,
  // and the body left in the stream
  net_http_request_reset(&req);
  test_assert(req.method == NULL && _req_header(&req, "Host") == NULL);
  const char *text = "\r\nPOST /form?a=1 HTTP/1.0\r\n"
                     "Host: h\r\n"
                     "X-Spaced: \t spaced value \t\r\n"
                     "Empty:\r\n"
                     "x-spaced: two\n"
                     "\r\n"
                     "BODY";
  s = sys_string_read(text);
  test_assert(net_http_request_read(s, &req) == 1);
  char body[8] = {0};
  test_assert(sys_iostream_read(s, body, sizeof(body) - 1) == 4);
  test_assert_strequal(body, "BODY");
  sys_iostream_close(s);
  test_assert_strequal(req.method, "POST");
  test_assert_strequal(req.target, "/form?a=1");
  test_assert(req.version == 10);
  test_assert_strequal(_req_header(&req, "host"), "h");
  test_assert_strequal(_req_header(&req, "X-SPACED"), "spaced value");
  test_assert_strequal(_req_header(&req, "Empty"), "");
  count = 0;
  for (key = NULL; (value = net_http_request_header_iter(&req, NULL, &key));) {
    count++;
    last_value = value;
  }
  test_assert(count == 4);
  test_assert_strequal(key, "x-spaced");
  test_assert_strequal(last_value, "two");

  // A header added after it's read, and the target parsed as a URL in place
  test_assert(net_http_request_add_header(&req, "Added", "yes"));
  test_assert_strequal(_req_header(&req, "added"), "yes");
  net_url_t url;
  char *target = (char *)req.target;
  test_assert(net_url_parse(target, 0, &url, target, strlen(target) + 1));
  test_assert_strequal(url.path, "/form");
  test_assert_strequal(url.query, "a=1");

  // The same, a few bytes at a time
  for (size_t step = 1; step <= 13; step += 4) {
    test_assert(_read_steps(true, &req, text, step) == 1);
    test_assert_strequal(req.target, "/form?a=1");
    test_assert_strequal(_req_header(&req, "X-Spaced"), "spaced value");
  }

  // Not there yet: a string stream's end isn't the end of the connection
  s = sys_string_read("GET / HTTP/1.1\r\nHost: h\r\n");
  test_assert(net_http_request_read(s, &req) == 0);
  sys_iostream_close(s);
  s = sys_string_read("\r\n");
  test_assert(net_http_request_read(s, &req) == 1);
  sys_iostream_close(s);
  test_assert_strequal(req.method, "GET");

  // Malformed, or too big
  const char *bad[] = {
      "GET / HTTP/2.0\r\n\r\n",
      "GET /a b HTTP/1.1\r\n\r\n",
      "GET  / HTTP/1.1\r\n\r\n",
      "G@T / HTTP/1.1\r\n\r\n",
      "GET / HTTP/1.1\r\nNoColon\r\n\r\n",
      "GET / HTTP/1.1\r\nKey : v\r\n\r\n",
      "GET / HTTP/1.1\r\nK: v\r\n folded\r\n\r\n",
      "GET / HTTP/1.1\r\nK: a\rb\r\n\r\n",
  };
  for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
    s = sys_string_read(bad[i]);
    test_assert(net_http_request_read(s, &req) == -1);
    sys_iostream_close(s);
  }
  // A head which exactly fits what it's stored as, with CRLF or LF, and one
  // byte less: "GET / HTTP/1.0\0" is 15, then "K\0v\0" 4 more
  const char *fits[] = {"GET / HTTP/1.0\n\n", "GET / HTTP/1.0\r\n\r\n",
                        "GET / HTTP/1.0\r\nK:v\r\n\r\n"};
  const size_t fits_cap[] = {15, 15, 19};
  for (size_t i = 0; i < 3; i++) {
    test_assert(net_http_request_init(&small, fits_cap[i]));
    s = sys_string_read(fits[i]);
    test_assert(net_http_request_read(s, &small) == 1);
    sys_iostream_close(s);
    net_http_request_deinit(&small);
    test_assert(net_http_request_init(&small, fits_cap[i] - 1));
    s = sys_string_read(fits[i]);
    test_assert(net_http_request_read(s, &small) == -1);
    sys_iostream_close(s);
    net_http_request_deinit(&small);
  }

  // Too big to allocate
  test_assert(!net_http_request_init(&small, SIZE_MAX));
  test_assert(small.headers == NULL);

  // Part read: only whole lines are found, and nothing can be added
  test_assert(net_http_request_init(&small, 64));
  s = sys_string_read("GET / HTTP/1.1\r\nA: 1\r\nB: 2");
  test_assert(net_http_request_read(s, &small) == 0);
  sys_iostream_close(s);
  const char *k = NULL;
  test_assert_strequal(net_http_request_header_iter(&small, NULL, &k), "1");
  test_assert(net_http_request_header_iter(&small, NULL, &k) == NULL);
  test_assert(!net_http_request_add_header(&small, "C", "3"));
  s = sys_string_read("\r\n\r\n");
  test_assert(net_http_request_read(s, &small) == 1);
  sys_iostream_close(s);
  test_assert_strequal(_req_header(&small, "B"), "2");
  test_assert(net_http_request_add_header(&small, "C", "3"));
  net_http_request_deinit(&small);

  // A CR alone
  test_assert(net_http_request_init(&small, 64));
  s = sys_string_read("GET / HTTP/1.1\r\nA: 1\r2\r\n\r\n");
  test_assert(net_http_request_read(s, &small) == -1);
  sys_iostream_close(s);
  net_http_request_deinit(&small);

  test_assert(net_http_request_init(&small, 24));
  s = sys_string_read("GET / HTTP/1.1\r\nHost: example.com\r\n\r\n");
  test_assert(net_http_request_read(s, &small) == -1);
  sys_iostream_close(s);
  net_http_request_deinit(&small);
  net_http_request_deinit(&req);

  // A response, written with the usual reason and a few bytes at a time, and
  // read back
  net_http_response_t resp = {.status = 404};
  test_assert(net_http_response_init(&resp, 256));
  test_assert(net_http_response_add_header(&resp, "Content-Length", "0"));
  const char *want_resp = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n\r\n";
  _write_steps(false, &resp, 5, out, sizeof(out));
  test_assert_strequal(out, want_resp);
  resp.status = 299;
  s = sys_string_open(out, sizeof(out));
  test_assert(net_http_response_write(s, &resp) == 1);
  sys_iostream_close(s);
  test_assert_strequal(out, "HTTP/1.1 299 \r\nContent-Length: 0\r\n\r\n");
  resp.status = 99;
  s = sys_string_open(out, sizeof(out));
  test_assert(net_http_response_write(s, &resp) == -1);
  resp.status = 200;
  resp.reason = "Bad\r\n";
  test_assert(net_http_response_write(s, &resp) == -1);
  sys_iostream_close(s);

  test_assert(_read_steps(false, &resp, "HTTP/1.0 301 Moved Permanently\r\n"
                                        "Location: /there\r\n\r\n",
                          7) == 1);
  test_assert(resp.version == 10 && resp.status == 301);
  test_assert_strequal(resp.reason, "Moved Permanently");
  test_assert_strequal(_resp_header(&resp, "location"), "/there");
  test_assert(_read_steps(false, &resp, "HTTP/1.1 204\r\n\r\n", 64) == 1);
  test_assert(resp.status == 204);
  test_assert_strequal(resp.reason, "");
  test_assert(_resp_header(&resp, "Location") == NULL);
  test_assert(_read_steps(false, &resp, "HTTP/1.1 20 OK\r\n\r\n", 64) == -1);
  test_assert(_read_steps(false, &resp, "HTTP/1.1 2000 OK\r\n\r\n", 64) == -1);

  net_http_response_reset(&resp);
  test_assert(resp.status == 0 && resp.reason == NULL);
  net_http_response_deinit(&resp);
}

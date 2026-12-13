#include <picofuse/net.h>
#include <picofuse/sys.h>
#include <test/test.h>

// net_url_t - parsing, writing, escaping and resolving. Pure logic, so it
// runs the same on every platform.

static bool _equal(const char *a, const char *b) {
  return (a == NULL && b == NULL) || (a != NULL && b != NULL && strcmp(a, b) == 0);
}

// Parse str, check it's written back as want, and return it
static net_url_t _parse(const char *str, const char *want, char *out, size_t cap) {
  net_url_t url;
  char buf[256];
  test_assert(net_url_parse(str, 0, &url, out, cap));
  size_t n = net_url_to_string(&url, buf, sizeof(buf));
  test_assert(n == strlen(want));
  test_assert_strequal(buf, want);
  return url;
}

// Resolve ref against RFC 3986's base, section 5.4
static void _resolve(const net_url_t *base, const char *ref, const char *want) {
  char out[256], buf[256];
  net_url_t url;
  test_assert(net_url_resolve(base, ref, 0, &url, out, sizeof(out)));
  net_url_to_string(&url, buf, sizeof(buf));
  if (strcmp(buf, want) != 0) {
    sys_printf("resolve \"%s\": got \"%s\", want \"%s\"\n", ref, buf, want);
  }
  test_assert_strequal(buf, want);
}

test_main_sys(0) {
  char out[256], buf[256];
  net_url_t url;

  // Every part
  url = _parse("HTTP://us%40er:p%3Ass@Example.com:8080/a%20b/c?x=1&y=%41#f%20g",
               "http://us%40er:p%3Ass@Example.com:8080/a%20b/c?x=1&y=%41#f%20g",
               out, sizeof(out));
  test_assert_strequal(url.scheme, "http");
  test_assert_strequal(url.user, "us@er");
  test_assert_strequal(url.password, "p:ss");
  test_assert_strequal(url.host, "Example.com");
  test_assert(url.port == 8080);
  test_assert_strequal(url.path, "/a%20b/c");
  test_assert_strequal(url.query, "x=1&y=%41");
  test_assert_strequal(url.fragment, "f g");
  test_assert(net_url_port(&url) == 8080);

  // Absent and empty parts
  url = _parse("http://h", "http://h", out, sizeof(out));
  test_assert(url.path == NULL && url.query == NULL && url.fragment == NULL);
  test_assert(url.user == NULL && url.password == NULL && url.port == 0);
  test_assert(net_url_port(&url) == 80);
  url = _parse("http://@h:?#", "http://@h?#", out, sizeof(out));
  test_assert(_equal(url.user, "") && url.password == NULL);
  test_assert(_equal(url.query, "") && _equal(url.fragment, ""));
  test_assert(url.port == 0);
  url = _parse("file:///etc/hosts", "file:///etc/hosts", out, sizeof(out));
  test_assert(_equal(url.host, "") && _equal(url.path, "/etc/hosts"));
  url = _parse("", "", out, sizeof(out));
  test_assert(url.scheme == NULL && url.host == NULL && url.path == NULL);

  // IPv6
  url = _parse("https://[::1]:443/", "https://[::1]:443/", out, sizeof(out));
  test_assert_strequal(url.host, "::1");
  test_assert(net_url_port(&url) == 443);
  url = _parse("http://[2001:db8::192.0.2.1]", "http://[2001:db8::192.0.2.1]", out,
               sizeof(out));

  // A host with a ':' which isn't an IPv6 address
  url = _parse("custom://example%3Aname/", "custom://example%3Aname/", out,
               sizeof(out));
  test_assert_strequal(url.host, "example:name");

  // An escaped '/' stays in its segment
  url = _parse("http://h/a%2Fb/c", "http://h/a%2Fb/c", out, sizeof(out));
  net_url_to_request(&url, buf, sizeof(buf));
  test_assert_strequal(buf, "/a%2Fb/c");

  // References, and paths which mustn't be read as something else
  url = _parse("a/b?q", "a/b?q", out, sizeof(out));
  test_assert(url.scheme == NULL && url.host == NULL);
  url = _parse("mailto:x@y", "mailto:x@y", out, sizeof(out));
  test_assert_strequal(url.path, "x@y");
  url = _parse("./1:foo", "./1:foo", out, sizeof(out));
  url = _parse("a/b:c", "a/b:c", out, sizeof(out));
  url = _parse("./a:b", "./a:b", out, sizeof(out));
  test_assert_strequal(url.path, "./a:b");
  url.path = "a:b";
  net_url_to_string(&url, buf, sizeof(buf));
  test_assert_strequal(buf, "./a:b");
  url.path = "//x";
  net_url_to_string(&url, buf, sizeof(buf));
  test_assert_strequal(buf, "/.//x");

  // Not URLs, and url unchanged
  const char *bad[] = {
      "http://h/a b",    "http://h/%4",     "http://h/%zz",   "http://h:65536",
      "http://h:8x",     "http://[::1",     "http://[h]",     "http://[::1]x",
      "http://h#%00",    "http://u%00@h",   "http://h]/",     "http://h/a[b",
      "http://h:0/",     "http://h:00",     "http://h/?q=<x>", "http://h/a\\b",
      "http://h/\xc3\xa9", "http://[1:2]/", "http://[:::]/",  "1:foo",
      ":foo",            "http://u[@h/"};
  url.scheme = "unchanged";
  for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
    test_assert(!net_url_parse(bad[i], 0, &url, out, sizeof(out)));
  }
  test_assert_strequal(url.scheme, "unchanged");

  // With a length, one more than which always fits
  const char *long_url = "https://u:p@h:1/p/q?r#s TRAILING";
  size_t len = strlen("https://u:p@h:1/p/q?r#s");
  char tight[24];
  test_assert(sizeof(tight) == len + 1);
  test_assert(net_url_parse(long_url, len, &url, tight, sizeof(tight)));
  test_assert_strequal(url.fragment, "s");
  test_assert(!net_url_parse(long_url, len, &url, tight, 10));
  test_assert(net_url_parse("p", 0, &url, tight, 2));
  test_assert(!net_url_parse("p", 0, &url, tight, 1));

  // In place, with only the byte after it to spare, and from a request line
  char line[] = "HTTP://u%41:p@[::1]:8080/a%20b/c?x=%41#f%20g";
  test_assert(net_url_parse(line, 0, &url, line, sizeof(line)));
  test_assert(_equal(url.scheme, "http") && _equal(url.user, "uA"));
  test_assert(_equal(url.password, "p") && _equal(url.host, "::1"));
  test_assert(url.port == 8080 && _equal(url.path, "/a%20b/c"));
  test_assert(_equal(url.query, "x=%41") && _equal(url.fragment, "f g"));
  net_url_to_string(&url, buf, sizeof(buf));
  test_assert_strequal(buf, "http://uA:p@[::1]:8080/a%20b/c?x=%41#f%20g");
  char request[] = "GET /a%2Fb/../c?k=v HTTP/1.1\r\n";
  char *target = request + 4;
  size_t target_len = strlen("/a%2Fb/../c?k=v");
  test_assert(net_url_parse(target, target_len, &url, target,
                            sizeof(request) - 4));
  test_assert(_equal(url.path, "/a%2Fb/../c") && _equal(url.query, "k=v"));
  test_assert(url.scheme == NULL && url.host == NULL);
  test_assert(strcmp(target + target_len + 1, "HTTP/1.1\r\n") == 0);

  // Normalized, as a server would, against a root
  net_url_t root = {.path = "/"};
  char normal[64];
  test_assert(net_url_resolve(&root, "/a%2Fb/%2E%2E/c/./%7Ed?k", 0, &url, normal,
                              sizeof(normal)));
  test_assert(_equal(url.path, "/c/~d") && _equal(url.query, "k"));
  test_assert(net_url_resolve(&root, "/../../etc", 0, &url, normal, sizeof(normal)));
  test_assert_strequal(url.path, "/etc");

  // Building one, and the request
  net_url_t built = {.scheme = "http", .host = "example.com",
                     .path = "dir/a b?#%2F", .query = "k=a b", .fragment = "x"};
  test_assert(net_url_to_string(&built, buf, sizeof(buf)) ==
              strlen("http://example.com/dir/a%20b%3F%23%2F?k=a%20b#x"));
  test_assert_strequal(buf, "http://example.com/dir/a%20b%3F%23%2F?k=a%20b#x");
  net_url_to_request(&built, buf, sizeof(buf));
  test_assert_strequal(buf, "/dir/a%20b%3F%23%2F?k=a%20b");
  test_assert(net_url_to_host(&built, buf, sizeof(buf)) == strlen("example.com"));
  test_assert_strequal(buf, "example.com");
  built.path = NULL;
  built.query = NULL;
  test_assert(net_url_to_request(&built, buf, sizeof(buf)) == 1);
  test_assert_strequal(buf, "/");
  built.host = "example:name";
  net_url_to_host(&built, buf, sizeof(buf));
  test_assert_strequal(buf, "example%3Aname");
  built.host = "fe80::1";
  built.port = 80;
  net_url_to_string(&built, buf, sizeof(buf));
  test_assert_strequal(buf, "http://[fe80::1]:80#x");
  net_url_to_host(&built, buf, sizeof(buf));
  test_assert_strequal(buf, "[fe80::1]:80");
  net_url_t no_host = {.path = "/"};
  test_assert(net_url_to_host(&no_host, buf, sizeof(buf)) == 0);
  test_assert_strequal(buf, "");

  // Truncation, as sys_sprintf()
  char tiny[5];
  test_assert(net_url_to_string(&built, tiny, sizeof(tiny)) ==
              strlen("http://[fe80::1]:80#x"));
  test_assert_strequal(tiny, "http");
  test_assert(net_url_to_string(&built, NULL, 0) == strlen("http://[fe80::1]:80#x"));

  // Escaping each part
  const char *s = "a/b?c d+e&f=g:h@i%";
  net_url_escape(s, 0, net_url_part_path, buf, sizeof(buf));
  test_assert_strequal(buf, "a/b%3Fc%20d+e&f=g:h@i%25");
  net_url_escape(s, 0, net_url_part_segment, buf, sizeof(buf));
  test_assert_strequal(buf, "a%2Fb%3Fc%20d+e&f=g:h@i%25");
  net_url_escape(s, 0, net_url_part_query, buf, sizeof(buf));
  test_assert_strequal(buf, "a%2Fb%3Fc%20d%2Be%26f%3Dg%3Ah%40i%25");
  net_url_escape(s, 0, net_url_part_fragment, buf, sizeof(buf));
  test_assert_strequal(buf, "a/b?c%20d+e&f=g:h@i%25");
  net_url_escape(s, 0, net_url_part_userinfo, buf, sizeof(buf));
  test_assert_strequal(buf, "a%2Fb%3Fc%20d+e&f=g%3Ah%40i%25");
  test_assert(net_url_escape("\xff~", 0, net_url_part_query, NULL, 0) == 4);
  test_assert(net_url_escape("a\0b", 3, net_url_part_query, buf, sizeof(buf)) == 5);
  test_assert_strequal(buf, "a%00b");

  // Decoding, in place, and as a query
  char in[] = "a%20b+c%2b";
  ptrdiff_t n = net_url_parse_escaped(in, 0, net_url_part_path, NULL, 0);
  test_assert(n == 6);
  test_assert(net_url_parse_escaped(in, 0, net_url_part_query, in, sizeof(in)) == 6);
  test_assert(memcmp(in, "a b c+", 6) == 0);
  test_assert(net_url_parse_escaped("%41%4", 0, net_url_part_path, buf, 4) == -1);
  test_assert(net_url_parse_escaped("%41BC", 0, net_url_part_path, buf, 2) == 3);
  test_assert(memcmp(buf, "AB", 2) == 0);
  test_assert(net_url_parse_escaped("x%00", 0, net_url_part_path, buf, 4) == 2);
  test_assert(buf[1] == '\0');

  // Resolving: RFC 3986, section 5.4
  char base_out[64];
  net_url_t base;
  test_assert(net_url_parse("http://a/b/c/d;p?q", 0, &base, base_out, sizeof(base_out)));
  const char *cases[][2] = {
      {"g:h", "g:h"},
      {"g", "http://a/b/c/g"},
      {"./g", "http://a/b/c/g"},
      {"g/", "http://a/b/c/g/"},
      {"/g", "http://a/g"},
      {"//g", "http://g"},
      {"?y", "http://a/b/c/d;p?y"},
      {"g?y", "http://a/b/c/g?y"},
      {"#s", "http://a/b/c/d;p?q#s"},
      {"g#s", "http://a/b/c/g#s"},
      {"g?y#s", "http://a/b/c/g?y#s"},
      {";x", "http://a/b/c/;x"},
      {"g;x", "http://a/b/c/g;x"},
      {"g;x?y#s", "http://a/b/c/g;x?y#s"},
      {"", "http://a/b/c/d;p?q"},
      {".", "http://a/b/c/"},
      {"./", "http://a/b/c/"},
      {"..", "http://a/b/"},
      {"../", "http://a/b/"},
      {"../g", "http://a/b/g"},
      {"../..", "http://a/"},
      {"../../", "http://a/"},
      {"../../g", "http://a/g"},
      {"../../../g", "http://a/g"},
      {"../../../../g", "http://a/g"},
      {"/./g", "http://a/g"},
      {"/../g", "http://a/g"},
      {"g.", "http://a/b/c/g."},
      {".g", "http://a/b/c/.g"},
      {"g..", "http://a/b/c/g.."},
      {"..g", "http://a/b/c/..g"},
      {"./../g", "http://a/b/g"},
      {"./g/.", "http://a/b/c/g/"},
      {"g/./h", "http://a/b/c/g/h"},
      {"g/../h", "http://a/b/c/h"},
      {"g;x=1/./y", "http://a/b/c/g;x=1/y"},
      {"g;x=1/../y", "http://a/b/c/y"},
      {"g?y/./x", "http://a/b/c/g?y/./x"},
      {"g?y/../x", "http://a/b/c/g?y/../x"},
      {"g#s/./x", "http://a/b/c/g#s/./x"},
      {"g#s/../x", "http://a/b/c/g#s/../x"},
      {"http:g", "http:g"},
  };
  for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
    _resolve(&base, cases[i][0], cases[i][1]);
  }

  // A base with no path, and resolving into the base itself
  test_assert(net_url_parse("http://u@h:81", 0, &base, base_out, sizeof(base_out)));
  _resolve(&base, "g", "http://u@h:81/g");
  test_assert(net_url_resolve(&base, "x/y", 0, &base, out, sizeof(out)));
  net_url_to_string(&base, buf, sizeof(buf));
  test_assert_strequal(buf, "http://u@h:81/x/y");

  // The capacity the header promises, and not a byte less needed here
  test_assert(net_url_parse("http://a/b/c/d;p?q", 0, &base, base_out, sizeof(base_out)));
  size_t need = strlen("../g?y#s") + net_url_to_string(&base, NULL, 0) + 8;
  test_assert(net_url_resolve(&base, "../g?y#s", 0, &url, out, need));
  test_assert(!net_url_resolve(&base, "a b", 0, &url, out, sizeof(out)));
  test_assert(!net_url_resolve(&base, "../g?y#s", 0, &url, out, 8));
}

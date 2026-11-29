#include "../../src/picofuse/net/dns/private.h"
#include <picofuse/net.h>
#include <picofuse/sys.h>
#include <string.h>
#include <test/test.h>

// net_addr_parse(), and DNS's wire format: a query's bytes, and replies, built
// here, read as an answer, through compression and CNAMEs, or as not found, or
// failed, or ignored when they're another query's.

static bool parses(const char *str, net_addr_t *addr) { return net_addr_parse(str, addr); }

static void test_parse(void) {
  net_addr_t addr;
  test_assert(parses("192.168.4.1", &addr) && addr.family == net_addr_family_v4);
  test_assert(addr.addr.v4[0] == 192 && addr.addr.v4[3] == 1);
  test_assert(parses("0.0.0.0", &addr) && parses("255.255.255.255", &addr));
  const char *bad[] = {"", "1.2.3", "1.2.3.4.5", "256.1.1.1", "01.2.3.4", "1.2.3.4 ",
                       "a.b.c.d", "1..2.3", ":", ":1", "1:", "1:::2", "1::2::3",
                       "1:2:3:4:5:6:7:8:9", "12345::", "::1.2.3", "g::", "example.com"};
  for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
    if (parses(bad[i], &addr)) {
      sys_printf("[net_027] parsed \"%s\"\n", bad[i]);
      test_assert(false);
    }
  }
  test_assert(!net_addr_parse(NULL, &addr) && !net_addr_parse("1.2.3.4", NULL));

  test_assert(parses("::", &addr) && addr.family == net_addr_family_v6);
  for (int i = 0; i < 16; i++) {
    test_assert(addr.addr.v6[i] == 0);
  }
  test_assert(parses("::1", &addr) && addr.addr.v6[15] == 1 && addr.addr.v6[14] == 0);
  test_assert(parses("2001:db8::8:1", &addr));
  test_assert(addr.addr.v6[0] == 0x20 && addr.addr.v6[1] == 0x01 && addr.addr.v6[2] == 0x0d);
  test_assert(addr.addr.v6[3] == 0xb8 && addr.addr.v6[13] == 0x08 && addr.addr.v6[15] == 0x01);
  test_assert(addr.addr.v6[4] == 0 && addr.addr.v6[12] == 0);
  test_assert(parses("fe80::", &addr) && addr.addr.v6[0] == 0xfe && addr.addr.v6[15] == 0);
  test_assert(parses("1:2:3:4:5:6:7:8", &addr) && addr.addr.v6[15] == 8);
  test_assert(parses("::ffff:10.0.0.1", &addr));
  test_assert(addr.addr.v6[10] == 0xff && addr.addr.v6[11] == 0xff && addr.addr.v6[12] == 10);
  test_assert(addr.addr.v6[15] == 1);
  test_assert(parses("ABCD::EF", &addr) && addr.addr.v6[0] == 0xab && addr.addr.v6[15] == 0xef);
  test_assert(!parses("1:2:3:4:5:6:7::8", &addr)); // "::" for no group
}

static void test_query(void) {
  uint8_t buf[NET_DNS_MESSAGE_SIZE];
  size_t n = _net_dns_query(buf, sizeof(buf), 0x1234, "www.Example.com.", 1);
  static const uint8_t want[] = {0x12, 0x34, 0x01, 0x00, 0, 1, 0, 0, 0, 0, 0, 0,
                                 3, 'w', 'w', 'w', 7, 'E', 'x', 'a', 'm', 'p', 'l', 'e',
                                 3, 'c', 'o', 'm', 0, 0, 1, 0, 1};
  test_assert(n == sizeof(want) && memcmp(buf, want, n) == 0);

  // Names which won't do
  test_assert(_net_dns_query(buf, sizeof(buf), 1, "", 1) == 0);
  test_assert(_net_dns_query(buf, sizeof(buf), 1, ".", 1) == 0);
  test_assert(_net_dns_query(buf, sizeof(buf), 1, "a..b", 1) == 0);
  test_assert(_net_dns_query(buf, sizeof(buf), 1, ".a", 1) == 0);
  char label[70];
  memset(label, 'a', 64);
  label[64] = '\0';
  test_assert(_net_dns_query(buf, sizeof(buf), 1, label, 1) == 0);
  label[63] = '\0';
  test_assert(_net_dns_query(buf, sizeof(buf), 1, label, 1) > 0);
  test_assert(_net_dns_query(buf, 20, 1, "example.com", 1) == 0); // too small
}

///////////////////////////////////////////////////////////////////////////////
// A reply: the query, made a reply, and records after it

static uint8_t g_msg[NET_DNS_MESSAGE_SIZE];
static size_t g_len;

static void reply(uint16_t xid, const char *name, uint16_t qtype, uint16_t rcode) {
  g_len = _net_dns_query(g_msg, sizeof(g_msg), xid, name, qtype);
  test_assert(g_len > 0);
  g_msg[2] |= 0x80; // QR
  g_msg[3] = (uint8_t)(0x80 | rcode); // RA, and its code
}

static void put(const void *bytes, size_t n) {
  if (n == 0) {
    return;
  }
  memcpy(&g_msg[g_len], bytes, n);
  g_len += n;
}

// A record, whose owner is a name's bytes, such as a pointer to the question's
static void record(const uint8_t *owner, size_t owner_len, uint16_t type, uint32_t ttl,
                   const uint8_t *rdata, uint16_t rdlen) {
  put(owner, owner_len);
  uint8_t fixed[10] = {(uint8_t)(type >> 8), (uint8_t)type, 0, 1,
                       (uint8_t)(ttl >> 24), (uint8_t)(ttl >> 16), (uint8_t)(ttl >> 8),
                       (uint8_t)ttl, (uint8_t)(rdlen >> 8), (uint8_t)rdlen};
  put(fixed, sizeof(fixed));
  put(rdata, rdlen);
  g_msg[7]++; // one more answer
}

static const uint8_t QNAME[] = {0xC0, 12}; // the question's name

static _net_dns_reply_t parse(uint16_t xid, const char *name, uint16_t qtype,
                              net_addr_t *addrs, uint8_t *count, uint32_t *ttl) {
  return _net_dns_parse(g_msg, g_len, xid, name, qtype, addrs, NET_DNS_MAX_ADDRS, count, ttl);
}

static void test_reply(void) {
  net_addr_t addrs[NET_DNS_MAX_ADDRS];
  uint8_t count;
  uint32_t ttl;

  // Two A records, and a third, which doesn't fit; the least TTL
  reply(7, "example.com", 1, 0);
  record(QNAME, 2, 1, 300, (const uint8_t[]){93, 184, 215, 14}, 4);
  record(QNAME, 2, 1, 60, (const uint8_t[]){93, 184, 215, 15}, 4);
  record(QNAME, 2, 1, 30, (const uint8_t[]){93, 184, 215, 16}, 4);
  test_assert(parse(7, "EXAMPLE.com.", 1, addrs, &count, &ttl) == _net_dns_reply_done);
  test_assert(count == 2 && ttl == 60);
  test_assert(addrs[0].family == net_addr_family_v4 && addrs[0].addr.v4[3] == 14);
  test_assert(addrs[1].addr.v4[3] == 15);

  // Another's id or question, or a query, is ignored
  test_assert(parse(8, "example.com", 1, addrs, &count, &ttl) == _net_dns_reply_ignore);
  test_assert(parse(7, "example.org", 1, addrs, &count, &ttl) == _net_dns_reply_ignore);
  test_assert(parse(7, "example.com", 28, addrs, &count, &ttl) == _net_dns_reply_ignore);
  g_msg[2] &= 0x7F;
  test_assert(parse(7, "example.com", 1, addrs, &count, &ttl) == _net_dns_reply_ignore);

  // Cut short, it fails
  reply(7, "example.com", 1, 0);
  record(QNAME, 2, 1, 300, (const uint8_t[]){1, 2, 3, 4}, 4);
  g_len -= 2;
  test_assert(parse(7, "example.com", 1, addrs, &count, &ttl) == _net_dns_reply_failed);

  // Through a CNAME, whose target's compressed, to an AAAA
  reply(9, "www.example.com", 28, 0);
  uint8_t target[] = {4, 'e', 'd', 'g', 'e', 0xC0, 16}; // edge.example.com
  record(QNAME, 2, 5, 120, target, sizeof(target));
  size_t edge = g_len; // where its owner name is written out
  uint8_t owner[] = {4, 'e', 'd', 'g', 'e', 7, 'e', 'x', 'a', 'm', 'p', 'l', 'e', 3, 'c', 'o', 'm', 0};
  uint8_t v6[16] = {0x20, 0x01, 0x0d, 0xb8, [15] = 1};
  record(owner, sizeof(owner), 28, 600, v6, 16);
  (void)edge;
  test_assert(parse(9, "www.example.com", 28, addrs, &count, &ttl) == _net_dns_reply_done);
  test_assert(count == 1 && ttl == 120 && addrs[0].family == net_addr_family_v6);
  test_assert(addrs[0].addr.v6[0] == 0x20 && addrs[0].addr.v6[15] == 1);

  // A record for another name isn't taken for ours
  reply(10, "a.example.com", 1, 0);
  uint8_t other[] = {1, 'b', 0xC0, 14}; // b.example.com
  record(other, sizeof(other), 1, 300, (const uint8_t[]){1, 2, 3, 4}, 4);
  test_assert(parse(10, "a.example.com", 1, addrs, &count, &ttl) == _net_dns_reply_notfound);

  // NXDOMAIN, and a server's failure
  reply(11, "nowhere.example", 1, 3);
  test_assert(parse(11, "nowhere.example", 1, addrs, &count, &ttl) == _net_dns_reply_notfound);
  reply(12, "example.com", 1, 2);
  test_assert(parse(12, "example.com", 1, addrs, &count, &ttl) == _net_dns_reply_failed);

  // A label with a dot in it isn't two labels
  reply(14, "a.b", 1, 0);
  uint8_t dotted[] = {3, 'a', '.', 'b', 0};
  record(dotted, sizeof(dotted), 1, 300, (const uint8_t[]){1, 2, 3, 4}, 4);
  test_assert(parse(14, "a.b", 1, addrs, &count, &ttl) == _net_dns_reply_failed);

  // A CNAME's target is its own data, not the next record's owner
  reply(15, "example.com", 1, 0);
  record(QNAME, 2, 5, 300, NULL, 0);
  uint8_t next[] = {4, 'e', 'v', 'i', 'l', 0};
  record(next, sizeof(next), 1, 300, (const uint8_t[]){6, 6, 6, 6}, 4);
  test_assert(parse(15, "example.com", 1, addrs, &count, &ttl) == _net_dns_reply_failed);

  // Truncated, it's not the whole answer, with addresses or without
  reply(16, "example.com", 1, 0);
  record(QNAME, 2, 1, 300, (const uint8_t[]){1, 2, 3, 4}, 4);
  g_msg[2] |= 0x02; // TC
  test_assert(parse(16, "example.com", 1, addrs, &count, &ttl) == _net_dns_reply_failed);
  reply(17, "example.com", 1, 0);
  g_msg[2] |= 0x02;
  test_assert(parse(17, "example.com", 1, addrs, &count, &ttl) == _net_dns_reply_failed);

  // A pointer loop fails, rather than spinning
  reply(13, "example.com", 1, 0);
  uint8_t loop[] = {0xC0, (uint8_t)g_len};
  record(loop, sizeof(loop), 1, 300, (const uint8_t[]){1, 2, 3, 4}, 4);
  test_assert(parse(13, "example.com", 1, addrs, &count, &ttl) == _net_dns_reply_failed);
}

test_main_sys(0) {
  test_parse();
  test_query();
  test_reply();
  sys_printf("[net_027] addresses, queries and replies\n");
}

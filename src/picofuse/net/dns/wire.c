#include "private.h"
#include <string.h>

#define DNS_HEADER_SIZE 12
#define DNS_FLAG_QR 0x8000u
#define DNS_FLAG_TC 0x0200u
#define DNS_FLAG_RD 0x0100u
#define DNS_OPCODE_MASK 0x7800u
#define DNS_RCODE_MASK 0x000Fu
#define DNS_RCODE_NXDOMAIN 3u
#define DNS_TYPE_CNAME 5u
#define DNS_CLASS_IN 1u
#define DNS_MAX_JUMPS 16
#define DNS_MAX_CNAMES 8

static uint16_t _get16(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }

static uint32_t _get32(const uint8_t *p) {
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static void _put16(uint8_t *p, uint16_t v) {
  p[0] = (uint8_t)(v >> 8);
  p[1] = (uint8_t)v;
}

static char _lower(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c; }

// Names compare without case, and without a final dot
static bool _same_name(const char *a, const char *b) {
  size_t la = strlen(a), lb = strlen(b);
  la -= (la > 0 && a[la - 1] == '.');
  lb -= (lb > 0 && b[lb - 1] == '.');
  if (la != lb) {
    return false;
  }
  for (size_t i = 0; i < la; i++) {
    if (_lower(a[i]) != _lower(b[i])) {
      return false;
    }
  }
  return true;
}

///////////////////////////////////////////////////////////////////////////////
// QUERY

size_t _net_dns_query(uint8_t *buf, size_t size, uint16_t xid, const char *name,
                      uint16_t qtype) {
  if (buf == NULL || name == NULL || name[0] == '\0') {
    return 0;
  }
  size_t len = strlen(name);
  if (name[len - 1] == '.') {
    len--; // the root's implied
  }
  // Header, labels and their lengths, the root, type and class
  if (len == 0 || len > NET_DNS_MAX_NAME || size < DNS_HEADER_SIZE + len + 2 + 4) {
    return 0;
  }
  memset(buf, 0, DNS_HEADER_SIZE);
  _put16(&buf[0], xid);
  _put16(&buf[2], DNS_FLAG_RD);
  _put16(&buf[4], 1); // one question

  size_t at = DNS_HEADER_SIZE;
  size_t start = 0;
  while (start <= len) {
    size_t end = start;
    while (end < len && name[end] != '.') {
      end++;
    }
    size_t label = end - start;
    if (label == 0 || label > 63) {
      return 0; // an empty or too long label
    }
    buf[at++] = (uint8_t)label;
    memcpy(&buf[at], &name[start], label);
    at += label;
    start = end + 1;
  }
  buf[at++] = 0;
  _put16(&buf[at], qtype);
  _put16(&buf[at + 2], DNS_CLASS_IN);
  return at + 4;
}

///////////////////////////////////////////////////////////////////////////////
// REPLY

// A name at offset, through any compression pointers, as dotted text in out;
// next is where what follows it starts. False if it doesn't parse or fit.
static bool _read_name(const uint8_t *msg, size_t len, size_t offset, char *out,
                       size_t cap, size_t *next) {
  size_t n = 0;
  int jumps = 0;
  bool jumped = false;
  for (;;) {
    if (offset >= len) {
      return false;
    }
    uint8_t b = msg[offset];
    if ((b & 0xC0) == 0xC0) {
      if (offset + 1 >= len || ++jumps > DNS_MAX_JUMPS) {
        return false;
      }
      if (!jumped && next != NULL) {
        *next = offset + 2;
      }
      jumped = true;
      offset = ((size_t)(b & 0x3F) << 8) | msg[offset + 1];
      continue;
    }
    if ((b & 0xC0) != 0) {
      return false; // reserved label types
    }
    if (b == 0) {
      if (!jumped && next != NULL) {
        *next = offset + 1;
      }
      if (cap == 0) {
        return false;
      }
      out[n] = '\0';
      return true;
    }
    if (offset + 1 + b > len || n + b + 2 > cap) {
      return false;
    }
    // A host name's labels have no dots or NULs, which would make another name
    // of it as text
    if (memchr(&msg[offset + 1], '.', b) != NULL ||
        memchr(&msg[offset + 1], '\0', b) != NULL) {
      return false;
    }
    if (n > 0) {
      out[n++] = '.';
    }
    memcpy(&out[n], &msg[offset + 1], b);
    n += b;
    offset += 1 + (size_t)b;
  }
}

_net_dns_reply_t _net_dns_parse(const uint8_t *msg, size_t len, uint16_t xid,
                                const char *name, uint16_t qtype,
                                net_addr_t *addrs, uint8_t max, uint8_t *count,
                                uint32_t *ttl) {
  *count = 0;
  *ttl = UINT32_MAX;
  if (msg == NULL || len < DNS_HEADER_SIZE || _get16(&msg[0]) != xid) {
    return _net_dns_reply_ignore;
  }
  uint16_t flags = _get16(&msg[2]);
  if (!(flags & DNS_FLAG_QR) || (flags & DNS_OPCODE_MASK) != 0) {
    return _net_dns_reply_ignore;
  }

  // Its question must be ours
  char owner[NET_DNS_MAX_NAME + 2];
  size_t at = DNS_HEADER_SIZE;
  if (_get16(&msg[4]) != 1 ||
      !_read_name(msg, len, at, owner, sizeof(owner), &at) || at + 4 > len ||
      !_same_name(owner, name) || _get16(&msg[at]) != qtype ||
      _get16(&msg[at + 2]) != DNS_CLASS_IN) {
    return _net_dns_reply_ignore;
  }
  at += 4;

  // Truncated, it's not the whole answer, and this resolver has no TCP to ask
  // for it
  if (flags & DNS_FLAG_TC) {
    return _net_dns_reply_failed;
  }
  uint16_t rcode = flags & DNS_RCODE_MASK;
  if (rcode == DNS_RCODE_NXDOMAIN) {
    return _net_dns_reply_notfound;
  }
  if (rcode != 0) {
    return _net_dns_reply_failed;
  }

  // The answers, where each record starts, followed through CNAMEs from name
  uint16_t answers = _get16(&msg[6]);
  size_t first = at;
  char target[NET_DNS_MAX_NAME + 2];
  strncpy(target, name, sizeof(target) - 1);
  target[sizeof(target) - 1] = '\0';
  for (int hop = 0; hop <= DNS_MAX_CNAMES; hop++) {
    bool followed = false;
    at = first;
    for (uint16_t i = 0; i < answers; i++) {
      if (!_read_name(msg, len, at, owner, sizeof(owner), &at) || at + 10 > len) {
        return _net_dns_reply_failed;
      }
      uint16_t type = _get16(&msg[at]);
      uint16_t class = _get16(&msg[at + 2]);
      uint32_t rttl = _get32(&msg[at + 4]);
      uint16_t rdlen = _get16(&msg[at + 8]);
      size_t rdata = at + 10;
      if (rdata + rdlen > len) {
        return _net_dns_reply_failed;
      }
      at = rdata + rdlen;
      if (class != DNS_CLASS_IN || !_same_name(owner, target)) {
        continue;
      }
      if (type == DNS_TYPE_CNAME && !followed) {
        // Its target is all of its data, though it may point elsewhere
        char alias[NET_DNS_MAX_NAME + 2];
        size_t end = 0;
        if (!_read_name(msg, len, rdata, alias, sizeof(alias), &end) ||
            end != rdata + rdlen) {
          return _net_dns_reply_failed;
        }
        memcpy(target, alias, sizeof(target));
        *ttl = rttl < *ttl ? rttl : *ttl;
        followed = true;
      } else if (type == qtype) {
        size_t size = (qtype == 1) ? 4 : 16;
        if (rdlen != size || *count >= max) {
          continue;
        }
        net_addr_t *addr = &addrs[(*count)++];
        memset(addr, 0, sizeof(*addr));
        addr->family = (qtype == 1) ? net_addr_family_v4 : net_addr_family_v6;
        memcpy(size == 4 ? addr->addr.v4 : addr->addr.v6, &msg[rdata], size);
        *ttl = rttl < *ttl ? rttl : *ttl;
      }
    }
    if (*count > 0 || !followed) {
      break;
    }
  }
  if (*count == 0) {
    *ttl = 0;
    return _net_dns_reply_notfound; // no address of qtype
  }
  return _net_dns_reply_done;
}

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
#define DNS_MAX_ENCODED 255 // a name, in labels and their lengths

static uint16_t _get16(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }

static uint32_t _get32(const uint8_t *p) {
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static void _put16(uint8_t *p, uint16_t v) {
  p[0] = (uint8_t)(v >> 8);
  p[1] = (uint8_t)v;
}

static char _lower(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c; }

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
//
// Names are compared where they are in the message, label by label, rather than
// copied out, so a reply needs no buffers for them

// The next label of a name at *offset, through compression pointers: its length,
// and where its bytes start; 0 at the name's end, or -1 if it won't parse. *end
// is set where what follows the name starts, once it's known.
static int _next_label(const uint8_t *msg, size_t len, size_t *offset, size_t *end,
                       bool *jumped, int *jumps, size_t *total, size_t *label) {
  for (;;) {
    if (*offset >= len) {
      return -1;
    }
    uint8_t b = msg[*offset];
    if ((b & 0xC0) == 0xC0) {
      if (*offset + 1 >= len || ++*jumps > DNS_MAX_JUMPS) {
        return -1;
      }
      if (!*jumped) {
        *end = *offset + 2;
        *jumped = true;
      }
      *offset = ((size_t)(b & 0x3F) << 8) | msg[*offset + 1];
      continue;
    }
    if ((b & 0xC0) != 0) {
      return -1; // reserved label types
    }
    *total += 1 + (size_t)b;
    if (*total > DNS_MAX_ENCODED || *offset + 1 + b > len) {
      return -1;
    }
    if (b == 0) {
      if (!*jumped) {
        *end = *offset + 1;
      }
      return 0;
    }
    // A host name's labels have no dots or NULs, which would make another name
    // of it as text
    if (memchr(&msg[*offset + 1], '.', b) != NULL ||
        memchr(&msg[*offset + 1], '\0', b) != NULL) {
      return -1;
    }
    *label = *offset + 1;
    *offset += 1 + (size_t)b;
    return b;
  }
}

// A name's parts, as it's walked
typedef struct {
  size_t offset, end, total;
  bool jumped;
  int jumps;
} _walk_t;

static _walk_t _walk(size_t offset) { return (_walk_t){.offset = offset}; }

static int _walk_next(const uint8_t *msg, size_t len, _walk_t *w, size_t *label) {
  return _next_label(msg, len, &w->offset, &w->end, &w->jumped, &w->jumps, &w->total,
                     label);
}

// Skips a name: where what follows it starts, or 0 if it won't parse
static size_t _skip_name(const uint8_t *msg, size_t len, size_t offset) {
  _walk_t w = _walk(offset);
  size_t label;
  int n;
  while ((n = _walk_next(msg, len, &w, &label)) > 0) {
  }
  return n == 0 ? w.end : 0;
}

// Whether the name at offset is the first nlen characters of name, without case:
// 1, 0, or -1 if it won't parse
static int _name_is(const uint8_t *msg, size_t len, size_t offset, const char *name,
                    size_t nlen) {
  _walk_t w = _walk(offset);
  size_t label;
  size_t at = 0; // in name
  bool same = true;
  int n;
  while ((n = _walk_next(msg, len, &w, &label)) > 0) {
    if (same && at + (size_t)n > nlen) {
      same = false;
    }
    for (int i = 0; same && i < n; i++) {
      if (_lower(name[at + i]) != _lower((char)msg[label + i])) {
        same = false;
      }
    }
    if (same) {
      at += (size_t)n;
      if (at < nlen && name[at] == '.') {
        at++;
      } else if (at < nlen) {
        same = false;
      }
    }
  }
  if (n < 0) {
    return -1;
  }
  return same && at == nlen;
}

// Whether two names in the message are the same, without case: 1, 0, or -1
static int _names_same(const uint8_t *msg, size_t len, size_t a, size_t b) {
  _walk_t wa = _walk(a), wb = _walk(b);
  size_t la = 0, lb = 0;
  for (;;) {
    int na = _walk_next(msg, len, &wa, &la);
    int nb = _walk_next(msg, len, &wb, &lb);
    if (na < 0 || nb < 0) {
      return -1;
    }
    if (na != nb) {
      return 0;
    }
    if (na == 0) {
      return 1;
    }
    for (int i = 0; i < na; i++) {
      if (_lower((char)msg[la + i]) != _lower((char)msg[lb + i])) {
        return 0;
      }
    }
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

  // Its question must be ours: the name's compared without a final dot
  size_t nlen = strlen(name);
  nlen -= (nlen > 0 && name[nlen - 1] == '.');
  if (nlen == 0 || nlen > NET_DNS_MAX_NAME) {
    return _net_dns_reply_ignore;
  }
  size_t at = DNS_HEADER_SIZE;
  if (_get16(&msg[4]) != 1 || _name_is(msg, len, at, name, nlen) != 1) {
    return _net_dns_reply_ignore;
  }
  at = _skip_name(msg, len, at);
  if (at == 0 || at + 4 > len || _get16(&msg[at]) != qtype ||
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

  // The answers, followed through CNAMEs from our name: the target's our name
  // until a CNAME's followed, and then where its name is in the message
  uint16_t answers = _get16(&msg[6]);
  size_t first = at;
  size_t target = 0; // 0 for our name
  for (int hop = 0; hop <= DNS_MAX_CNAMES; hop++) {
    bool followed = false;
    at = first;
    for (uint16_t i = 0; i < answers; i++) {
      size_t owner = at;
      at = _skip_name(msg, len, owner);
      if (at == 0 || at + 10 > len) {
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
      int same = target == 0 ? _name_is(msg, len, owner, name, nlen)
                             : _names_same(msg, len, owner, target);
      if (same < 0) {
        return _net_dns_reply_failed;
      }
      if (class != DNS_CLASS_IN || same == 0) {
        continue;
      }
      if (type == DNS_TYPE_CNAME && !followed) {
        // Its target is all of its data, though it may point elsewhere
        if (_skip_name(msg, len, rdata) != rdata + rdlen) {
          return _net_dns_reply_failed;
        }
        target = rdata;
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

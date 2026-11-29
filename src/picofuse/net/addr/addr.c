#include <picofuse/net.h>
#include <picofuse/sys.h>
#include <string.h>

///////////////////////////////////////////////////////////////////////////////
// METHODS

net_addr_t net_addr_v4(uint8_t a, uint8_t b, uint8_t c, uint8_t d) {
  net_addr_t addr;
  addr.family = net_addr_family_v4;
  addr.addr.v4[0] = a;
  addr.addr.v4[1] = b;
  addr.addr.v4[2] = c;
  addr.addr.v4[3] = d;
  return addr;
}

net_addr_t net_addr_v4_any(void) { return net_addr_v4(0, 0, 0, 0); }

net_addr_t net_addr_v6(const uint8_t bytes[16]) {
  net_addr_t addr;
  addr.family = net_addr_family_v6;
  memcpy(addr.addr.v6, bytes, sizeof(addr.addr.v6));
  return addr;
}

net_addr_t net_addr_v6_any(void) {
  net_addr_t addr;
  addr.family = net_addr_family_v6;
  memset(addr.addr.v6, 0, sizeof(addr.addr.v6));
  return addr;
}

size_t net_addr_to_string(const net_addr_t *addr, char *buf, size_t buf_size) {
  if (addr == NULL) {
    if (buf != NULL && buf_size > 0) {
      buf[0] = '\0';
    }
    return 0;
  }

  if (addr->family == net_addr_family_v4) {
    return sys_sprintf(buf, buf_size, "%u.%u.%u.%u", (unsigned)addr->addr.v4[0],
                       (unsigned)addr->addr.v4[1], (unsigned)addr->addr.v4[2],
                       (unsigned)addr->addr.v4[3]);
  }

  if (addr->family == net_addr_family_v6) {
    // Full form (8 groups of 4 hex digits), no "::" zero-compression.
    return sys_sprintf(buf, buf_size,
                       "%02x%02x:%02x%02x:%02x%02x:%02x%02x:%02x%02x:%02x%02x:%"
                       "02x%02x:%02x%02x",
                       (unsigned)addr->addr.v6[0], (unsigned)addr->addr.v6[1],
                       (unsigned)addr->addr.v6[2], (unsigned)addr->addr.v6[3],
                       (unsigned)addr->addr.v6[4], (unsigned)addr->addr.v6[5],
                       (unsigned)addr->addr.v6[6], (unsigned)addr->addr.v6[7],
                       (unsigned)addr->addr.v6[8], (unsigned)addr->addr.v6[9],
                       (unsigned)addr->addr.v6[10], (unsigned)addr->addr.v6[11],
                       (unsigned)addr->addr.v6[12], (unsigned)addr->addr.v6[13],
                       (unsigned)addr->addr.v6[14],
                       (unsigned)addr->addr.v6[15]);
  }

  // Unknown family
  if (buf != NULL && buf_size > 0) {
    buf[0] = '\0';
  }
  return 0;
}

// A dotted quad, all of str: four decimal parts, each 0-255, without leading
// zeros, so "010" isn't taken for 10 or 8
static bool _net_addr_parse_v4(const char *str, uint8_t out[4]) {
  for (int part = 0; part < 4; part++) {
    if (part > 0 && *str++ != '.') {
      return false;
    }
    if (*str < '0' || *str > '9') {
      return false;
    }
    unsigned value = 0;
    const char *start = str;
    while (*str >= '0' && *str <= '9') {
      value = value * 10 + (unsigned)(*str++ - '0');
      if (value > 255 || str - start > 3) {
        return false;
      }
    }
    if (str - start > 1 && *start == '0') {
      return false;
    }
    out[part] = (uint8_t)value;
  }
  return *str == '\0';
}

static int _net_addr_hex(char c) {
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

// Groups of 1-4 hex digits, eight of them, or fewer with one "::" for the zeros
// missing, and maybe a dotted quad for the last two
static bool _net_addr_parse_v6(const char *str, uint8_t out[16]) {
  uint8_t bytes[16] = {0};
  int n = 0;    // bytes so far
  int gap = -1; // where "::" is, in bytes
  if (str[0] == ':') {
    if (str[1] != ':') {
      return false;
    }
    gap = 0;
    str += 2;
  }
  while (*str != '\0') {
    if (n >= 16) {
      return false;
    }
    // A dotted quad, last, in place of two groups
    const char *dot = str;
    while (*dot != '\0' && *dot != ':' && *dot != '.') {
      dot++;
    }
    if (*dot == '.') {
      if (n > 12 || !_net_addr_parse_v4(str, &bytes[n])) {
        return false;
      }
      n += 4;
      break;
    }
    unsigned value = 0;
    int digits = 0;
    int d;
    while ((d = _net_addr_hex(*str)) >= 0) {
      value = (value << 4) | (unsigned)d;
      str++;
      if (++digits > 4) {
        return false;
      }
    }
    if (digits == 0) {
      return false;
    }
    bytes[n++] = (uint8_t)(value >> 8);
    bytes[n++] = (uint8_t)value;
    if (*str == ':') {
      str++;
      if (*str == ':') {
        if (gap >= 0) {
          return false; // only one
        }
        gap = n;
        str++;
      } else if (*str == '\0') {
        return false; // a trailing single ':'
      }
    } else if (*str != '\0') {
      return false;
    }
  }
  if (gap < 0) {
    if (n != 16) {
      return false;
    }
  } else {
    if (n > 14) {
      return false; // "::" stands for one group at least
    }
    int tail = n - gap;
    memmove(&bytes[16 - tail], &bytes[gap], (size_t)tail);
    memset(&bytes[gap], 0, (size_t)(16 - tail - gap));
  }
  memcpy(out, bytes, 16);
  return true;
}

bool net_addr_parse(const char *str, net_addr_t *addr) {
  if (str == NULL || addr == NULL) {
    return false;
  }
  net_addr_t parsed = {0};
  if (_net_addr_parse_v4(str, parsed.addr.v4)) {
    parsed.family = net_addr_family_v4;
  } else if (strchr(str, ':') != NULL && _net_addr_parse_v6(str, parsed.addr.v6)) {
    parsed.family = net_addr_family_v6;
  } else {
    return false;
  }
  *addr = parsed;
  return true;
}

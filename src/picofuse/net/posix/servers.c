#include "../dns/private.h"
#include <stdio.h>
#include <string.h>

// /etc/resolv.conf's nameserver lines, in order, read each time, as they change
// with the network. On a Mac, that ignores DNS which is per interface, such as a
// VPN's for its own domains.
size_t _net_dns_system_servers(net_addr_t *addrs, size_t max) {
  FILE *f = fopen("/etc/resolv.conf", "r");
  if (f == NULL) {
    return 0;
  }
  size_t n = 0;
  char line[256];
  while (n < max && fgets(line, sizeof(line), f) != NULL) {
    char *p = line;
    while (*p == ' ' || *p == '\t') {
      p++;
    }
    if (strncmp(p, "nameserver", 10) != 0 || (p[10] != ' ' && p[10] != '\t')) {
      continue;
    }
    p += 10;
    while (*p == ' ' || *p == '\t') {
      p++;
    }
    // The address, to the end of the line, or an IPv6 zone ("%en0"), which
    // net_addr_t can't hold, so the address is left out
    char *end = p;
    while (*end != '\0' && *end != '\n' && *end != '\r' && *end != ' ' &&
           *end != '\t' && *end != '#' && *end != ';') {
      end++;
    }
    *end = '\0';
    if (strchr(p, '%') == NULL && net_addr_parse(p, &addrs[n])) {
      n++;
    }
  }
  fclose(f);
  return n;
}

#include "../dns/private.h"

// No network, so no servers
size_t _net_dns_system_servers(net_addr_t *addrs, size_t max) {
  (void)addrs;
  (void)max;
  return 0;
}

#include "../dns/private.h"
#include "lwip/dhcp.h"
#include "lwip/pbuf.h"
#include "lwip/prot/dhcp.h"
#include "pico/cyw43_arch.h"
#include <string.h>

// DHCP's DNS servers, which lwIP keeps only with its own resolver, LWIP_DNS,
// which is off. lwipopts.h asks DHCP for them, and has it pass them here as it
// parses them: see LWIP_HOOK_DHCP_PARSE_OPTION.
#define DHCP_OPTION_DNS 6

static net_addr_t _net_dhcp_servers[NET_DNS_MAX_SERVERS];
static size_t _net_dhcp_nservers = 0;

// From inside lwIP's DHCP, so it only copies them
void _net_dhcp_parse_option(uint8_t option, uint8_t len, struct pbuf *p,
                            uint16_t offset) {
  if (option != DHCP_OPTION_DNS || len < 4 || p == NULL) {
    return;
  }
  size_t n = 0;
  for (uint16_t at = 0; at + 4 <= len && n < NET_DNS_MAX_SERVERS; at += 4) {
    uint8_t v4[4];
    if (pbuf_copy_partial(p, v4, sizeof(v4), (u16_t)(offset + at)) != sizeof(v4)) {
      break;
    }
    _net_dhcp_servers[n++] = net_addr_v4(v4[0], v4[1], v4[2], v4[3]);
  }
  _net_dhcp_nservers = n;
}

// From inside lwIP's DHCP, as it sends: a new lease, or one released, has none
// of the last one's servers. Renewing and rebinding keep them.
void _net_dhcp_send(uint8_t state, uint8_t msg_type) {
  if (state == DHCP_STATE_SELECTING || state == DHCP_STATE_REBOOTING ||
      msg_type == DHCP_RELEASE) {
    _net_dhcp_nservers = 0;
  }
}

// Under lwIP's lock, as DHCP may be writing them, and only while the station
// has a lease, as they're its
size_t _net_dns_system_servers(net_addr_t *addrs, size_t max) {
  // Before Wi-Fi's started, there's no lock to take, and no lease
  if (!cyw43_is_initialized(&cyw43_state)) {
    return 0;
  }
  cyw43_arch_lwip_begin();
  size_t n = _net_dhcp_nservers < max ? _net_dhcp_nservers : max;
  if (!dhcp_supplied_address(&cyw43_state.netif[CYW43_ITF_STA])) {
    n = 0;
  }
  memcpy(addrs, _net_dhcp_servers, n * sizeof(net_addr_t));
  cyw43_arch_lwip_end();
  return n;
}

#include "../private.h"

// No networking on this target: nothing connects, and nothing's accepted

uint32_t net_connect(net_proto_t proto, const net_addr_t *addr, uint16_t port,
                     uint32_t timeout_ms) {
  (void)proto;
  (void)addr;
  (void)port;
  (void)timeout_ms;
  return 0;
}

void net_connect_cancel(uint32_t id) { (void)id; }

void _net_connect_cancel_all(void) {}

bool _net_connect_poll(hid_device_t *device) {
  (void)device;
  return false;
}

bool _net_listener_poll(hid_device_t *device) {
  (void)device;
  return false;
}

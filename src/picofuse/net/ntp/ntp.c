#include "private.h"
#include "../dns/private.h"
#include "../private.h"
#include <string.h>

// Seconds between the NTP epoch (1900-01-01) and the Unix epoch (1970-01-01)
#define NET_NTP_EPOCH_OFFSET 2208988800ULL

// How long a reply's waited for, when net_ntp_init() is given 0
#define NET_NTP_DEFAULT_TIMEOUT_MS 3000

// How often net_ntp_read() checks for its reply
#define NET_NTP_POLL_MS 20

///////////////////////////////////////////////////////////////////////////////
// GLOBALS

static struct net_ntp_t _net_ntp_singleton = {0};

// While the handle's claimed: net_ntp_init() claims it under the net module's
// lock, so two threads can't both have it, and net_ntp_deinit() releases it last
static bool _net_ntp_claimed = false;

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

static bool _net_ntp_valid(const net_ntp_t *ntp) {
  return ntp != NULL && ntp == &_net_ntp_singleton && ntp->active;
}

static void _net_ntp_close(net_ntp_t *ntp) {
  if (ntp->lookup != 0) {
    net_dns_cancel(ntp->dns, ntp->lookup);
    ntp->lookup = 0;
  }
  if (ntp->conn != NULL) {
    sys_iostream_close(ntp->conn);
    ntp->conn = NULL;
  }
  ntp->got = 0;
}

hid_device_t *_net_ntp_device(void) {
  return _net_ntp_singleton.device;
}

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

net_ntp_t *net_ntp_init(const net_addr_t *addr, uint16_t port,
                        uint32_t timeout_ms) {
  _net_sync_shared_lock();
  bool claimed = _net_ntp_claimed;
  _net_ntp_claimed = true;
  _net_sync_shared_unlock();
  if (claimed) {
    return NULL;
  }
  // A HID device still registered for the last stays this one's, with its
  // schedule, until it's deregistered
  hid_device_t *device = _net_ntp_singleton.device;
  uint32_t interval_ms = _net_ntp_singleton.interval_ms;
  uint64_t next_ms = _net_ntp_singleton.next_ms;
  _net_ntp_singleton = (struct net_ntp_t){0};
  if (device != NULL) {
    _net_ntp_singleton.device = device;
    _net_ntp_singleton.interval_ms = interval_ms;
    _net_ntp_singleton.next_ms = next_ms;
  }
  _net_ntp_singleton.addr =
      (addr != NULL) ? *addr : net_addr_v4(NET_NTP_DEFAULT_ADDR);
  _net_ntp_singleton.port = (port != 0) ? port : NET_NTP_PORT;
  _net_ntp_singleton.timeout_ms =
      (timeout_ms != 0) ? timeout_ms : NET_NTP_DEFAULT_TIMEOUT_MS;
  _net_ntp_singleton.active = true;
  return &_net_ntp_singleton;
}

net_ntp_t *net_ntp_init_host(const char *host, uint16_t port,
                             uint32_t timeout_ms) {
  // Its length without a final dot, as the resolver measures it
  size_t len = host != NULL ? strlen(host) : 0;
  size_t name = len - (len > 0 && host[len - 1] == '.');
  if (name == 0 || name > NET_DNS_MAX_NAME) {
    return NULL;
  }
  net_ntp_t *ntp = net_ntp_init(NULL, port, timeout_ms);
  if (ntp == NULL) {
    return NULL;
  }
  ntp->dns = net_dns_init(0);
  if (ntp->dns == NULL) {
    net_ntp_deinit(ntp);
    return NULL;
  }
  memcpy(ntp->host, host, len + 1);
  return ntp;
}

void net_ntp_deinit(net_ntp_t *ntp) {
  if (!_net_ntp_valid(ntp)) {
    return;
  }
  _net_ntp_close(ntp);
  if (ntp->dns != NULL) {
    net_dns_deinit(ntp->dns);
    ntp->dns = NULL;
  }
  ntp->host[0] = '\0';
  ntp->active = false;
  _net_sync_shared_lock();
  _net_ntp_claimed = false;
  _net_sync_shared_unlock();
}

///////////////////////////////////////////////////////////////////////////////
// METHODS

// The request, to addr, once it's known
static bool _net_ntp_send(net_ntp_t *ntp) {
  // UDP: opening doesn't wait for anything
  ntp->conn = net_open(net_proto_udp, &ntp->addr, ntp->port, ntp->timeout_ms);
  if (ntp->conn == NULL) {
    sys_debugf("net", "ntp: net_open failed");
    return false;
  }

  // A client request is a reply's shape, zeroed but for its first byte:
  // LI=0 (no warning), VN=4 (NTPv4), Mode=3 (client) - 0b00'100'011 = 0x23
  memset(ntp->packet, 0, sizeof(ntp->packet));
  ntp->packet[0] = 0x23;
  size_t wrote = sys_iostream_write(ntp->conn, (char *)ntp->packet,
                                    sizeof(ntp->packet));
  if (wrote != sizeof(ntp->packet)) {
    sys_debugf("net", "ntp: write failed, wrote %zu/%zu bytes", wrote,
               sizeof(ntp->packet));
    _net_ntp_close(ntp);
    return false;
  }
  ntp->got = 0;
  ntp->sent_ms = sys_timestamp_ms();
  return true;
}

// With a name, it's looked up first, without waiting, and the request's sent
// once it's found: usually from the resolver's cache, at once
bool net_ntp_request(net_ntp_t *ntp) {
  if (!_net_ntp_valid(ntp) || ntp->conn != NULL || ntp->lookup != 0) {
    return false;
  }
  if (ntp->host[0] == '\0') {
    return _net_ntp_send(ntp);
  }
  ntp->lookup = _net_dns_lookup_quiet(ntp->dns, ntp->host, net_addr_family_v4);
  return ntp->lookup != 0;
}

// Its name's lookup: pending until it's found, and then the request's sent
static net_ntp_status_t _net_ntp_resolve(net_ntp_t *ntp) {
  net_dns_result_t result;
  net_dns_status_t status = net_dns_response(ntp->dns, ntp->lookup, &result);
  if (status == net_dns_status_pending) {
    return net_ntp_status_pending;
  }
  ntp->lookup = 0;
  if (status != net_dns_status_done || result.count == 0) {
    sys_debugf("net", "ntp: couldn't look up %s (%d)", ntp->host, (int)status);
    return net_ntp_status_failed;
  }
  ntp->addr = result.addrs[0];
  return _net_ntp_send(ntp) ? net_ntp_status_pending : net_ntp_status_failed;
}

net_ntp_status_t net_ntp_response(net_ntp_t *ntp, sys_date_t *date) {
  if (!_net_ntp_valid(ntp)) {
    return net_ntp_status_idle;
  }
  if (ntp->lookup != 0) {
    return _net_ntp_resolve(ntp);
  }
  if (ntp->conn == NULL) {
    return net_ntp_status_idle;
  }

  // What's arrived, without waiting for any more
  ntp->got += sys_iostream_read(ntp->conn, (char *)ntp->packet + ntp->got,
                                sizeof(ntp->packet) - ntp->got);
  if (ntp->got < sizeof(ntp->packet)) {
    if (sys_timestamp_ms() - ntp->sent_ms < ntp->timeout_ms) {
      return net_ntp_status_pending;
    }
    sys_debugf("net", "ntp: no reply after %ums, got %zu/%zu bytes",
               (unsigned)ntp->timeout_ms, ntp->got, sizeof(ntp->packet));
    _net_ntp_close(ntp);
    return net_ntp_status_failed;
  }
  _net_ntp_close(ntp);

  // Transmit timestamp (bytes 40-47): the moment the server sent its reply,
  // whole seconds since the NTP epoch then a binary fraction, both big-endian.
  // A plain SNTP client needs only this.
  const uint8_t *p = ntp->packet;
  uint32_t seconds = ((uint32_t)p[40] << 24) | ((uint32_t)p[41] << 16) |
                     ((uint32_t)p[42] << 8) | (uint32_t)p[43];
  uint32_t fraction = ((uint32_t)p[44] << 24) | ((uint32_t)p[45] << 16) |
                      ((uint32_t)p[46] << 8) | (uint32_t)p[47];
  if (seconds < NET_NTP_EPOCH_OFFSET) {
    sys_debugf("net", "ntp: implausible reply, seconds=%u", seconds);
    return net_ntp_status_failed; // before 1970
  }
  if (date != NULL) {
    date->seconds = (int64_t)(seconds - NET_NTP_EPOCH_OFFSET);
    date->nanoseconds = (int32_t)(((uint64_t)fraction * 1000000000ULL) >> 32);
    date->tzoffset = 0;
  }
  return net_ntp_status_done;
}

bool net_ntp_read(net_ntp_t *ntp, sys_date_t *date) {
  if (date == NULL || !net_ntp_request(ntp)) {
    return false;
  }
  for (;;) {
    switch (net_ntp_response(ntp, date)) {
    case net_ntp_status_pending:
      sys_sleep_ms(NET_NTP_POLL_MS);
      break;
    case net_ntp_status_done:
      return true;
    default:
      return false;
    }
  }
}

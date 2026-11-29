#pragma once
#include <picofuse/hid.h>
#include <picofuse/net.h>
#include <picofuse/sys.h>
#include <stddef.h>
#include <stdint.h>

// Standard 48-byte NTP client/server packet
#define NET_NTP_PACKET_SIZE 48

// A singleton, not a pool, matching hw_wifi_t's own reasoning: a device only
// ever needs one NTP source at a time. A socket's open only while a request's
// waiting for its reply.
struct net_ntp_t {
  // A server's name, looked up as each request's sent, or empty for addr: with
  // room for a final dot, and its terminator
  char host[NET_DNS_MAX_NAME + 2];
  net_dns_t *dns;    // shared, while there's a name
  uint32_t lookup;   // the name's lookup, while a request waits for it
  net_addr_t addr;
  uint16_t port;
  uint32_t timeout_ms;
  bool active;

  // The request waiting for its reply, if there is one
  sys_iostream_t *conn;
  uint64_t sent_ms;
  size_t got;
  uint8_t packet[NET_NTP_PACKET_SIZE];

  // Its HID device, if it's registered, and its schedule
  hid_device_t *device;
  int64_t last_seconds;
  uint32_t interval_ms;
  uint64_t next_ms;
};

// The HID device registered for it, or NULL
hid_device_t *_net_ntp_device(void);

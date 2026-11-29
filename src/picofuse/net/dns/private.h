#pragma once
#include <picofuse/hid.h>
#include <picofuse/net.h>
#include <picofuse/sys.h>
#include <stddef.h>
#include <stdint.h>

// The largest message over UDP, without EDNS
#define NET_DNS_MESSAGE_SIZE 512

// Tries per lookup, each to the next server
#define NET_DNS_TRIES 3

// The longest a cached answer's kept, whatever its TTL
#define NET_DNS_MAX_TTL_S (24u * 60u * 60u)

///////////////////////////////////////////////////////////////////////////////
// WIRE FORMAT

// A query for name, of qtype (1 for A, 28 for AAAA), with an id, into buf.
// Returns its size, or 0 if the name won't do or buf's too small.
size_t _net_dns_query(uint8_t *buf, size_t size, uint16_t xid, const char *name,
                      uint16_t qtype);

// What a reply says
typedef enum {
  _net_dns_reply_ignore = 0, // not this query's: another's id or question
  _net_dns_reply_done,       // addresses, and their least TTL
  _net_dns_reply_notfound,   // NXDOMAIN, or no address of qtype
  _net_dns_reply_failed,     // another error, or a reply which won't parse
} _net_dns_reply_t;

// Reads a reply to the query with xid for name, of qtype: the addresses of
// qtype for name, through any CNAMEs, up to max of them, and their least TTL
_net_dns_reply_t _net_dns_parse(const uint8_t *msg, size_t len, uint16_t xid,
                                const char *name, uint16_t qtype,
                                net_addr_t *addrs, uint8_t max, uint8_t *count,
                                uint32_t *ttl);

///////////////////////////////////////////////////////////////////////////////
// SERVERS

// The system's servers, up to max of them: DHCP's on a Pico, or
// /etc/resolv.conf's
size_t _net_dns_system_servers(net_addr_t *addrs, size_t max);

///////////////////////////////////////////////////////////////////////////////
// RESOLVER

typedef struct {
  uint32_t id; // 0 when it's free
  net_dns_status_t status;
  char name[NET_DNS_MAX_NAME + 1];
  net_addr_family_t family;
  bool quiet; // the net module's own, which its HID device doesn't report
  net_addr_t servers[NET_DNS_MAX_SERVERS];
  size_t nservers;
  unsigned tries;
  uint16_t xid;
  sys_iostream_t *conn;
  uint64_t deadline_ms; // when the lookup times out
  uint64_t try_ms;      // when this try does
  net_dns_result_t result;
} _net_dns_lookup_t;

// A name's kept as a 64-bit hash of it, without case, not the name itself
typedef struct {
  uint64_t hash;
  bool used;
  net_addr_family_t family;
  uint8_t count;
  net_addr_t addrs[NET_DNS_MAX_ADDRS];
  uint64_t expires_ms;
} _net_dns_entry_t;

struct net_dns_t {
  bool active;
  unsigned refs; // net_dns_init()s, less net_dns_deinit()s
  uint32_t timeout_ms;
  uint32_t ids;
  net_addr_t servers[NET_DNS_MAX_SERVERS];
  bool set[NET_DNS_MAX_SERVERS];
  _net_dns_lookup_t lookups[NET_DNS_MAX_LOOKUPS];
  _net_dns_entry_t cache[NET_DNS_CACHE_SIZE];
  hid_device_t *device;
};

// The resolver's lock, which each public function takes, and which
// _net_dns_poll() needs held
void _net_dns_lock(void);
void _net_dns_unlock(void);

// Moves every lookup on, without waiting, under the lock
void _net_dns_poll(net_dns_t *dns);

// A lookup for the net module itself, whose result's only from
// net_dns_response(), never the HID device's events
uint32_t _net_dns_lookup_quiet(net_dns_t *dns, const char *name,
                               net_addr_family_t family);

// The HID device registered for it, or NULL
hid_device_t *_net_dns_device(void);

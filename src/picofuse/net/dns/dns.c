#include "private.h"
#include <string.h>

// How long a lookup waits, across its tries, when net_dns_init() is given 0
#define NET_DNS_DEFAULT_TIMEOUT_MS 3000

// How often net_dns_resolve() checks
#define NET_DNS_POLL_MS 10

#define DNS_TYPE_A 1
#define DNS_TYPE_AAAA 28

///////////////////////////////////////////////////////////////////////////////
// GLOBALS

static struct net_dns_t _net_dns_singleton = {0};

// One reply at a time is read, and parsed at once
static uint8_t _net_dns_message[NET_DNS_MESSAGE_SIZE];

// Guards the resolver, and the message, across threads: each public function
// takes it, and the HID device's read. Made by the first net_dns_init(), and
// kept: _net_dns_made is 0 before, 1 while it's made, and 2 once it is, so two
// first inits at once don't both make one.
static sys_mutex_t *_net_dns_mutex = NULL;
static sys_atomic_t _net_dns_made = {0};

// Made once, by whichever init gets there first, while others wait for it
static bool _net_dns_make_mutex(void) {
  for (;;) {
    uint32_t state = 0;
    if (sys_atomic_compare_swap(&_net_dns_made, &state, 1)) {
      _net_dns_mutex = sys_mutex_init();
      sys_atomic_set(&_net_dns_made, _net_dns_mutex != NULL ? 2 : 0);
      return _net_dns_mutex != NULL;
    }
    if (state == 2) {
      return true;
    }
    sys_sleep_ms(1); // another's making it
  }
}

void _net_dns_lock(void) {
  if (_net_dns_mutex != NULL) {
    sys_mutex_lock(_net_dns_mutex);
  }
}

void _net_dns_unlock(void) {
  if (_net_dns_mutex != NULL) {
    sys_mutex_unlock(_net_dns_mutex);
  }
}

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

static bool _net_dns_valid(const net_dns_t *dns) {
  return dns != NULL && dns == &_net_dns_singleton && dns->active;
}

hid_device_t *_net_dns_device(void) {
  _net_dns_lock();
  hid_device_t *device = _net_dns_singleton.device;
  _net_dns_unlock();
  return device;
}

static uint16_t _net_dns_qtype(net_addr_family_t family) {
  return family == net_addr_family_v6 ? DNS_TYPE_AAAA : DNS_TYPE_A;
}

static bool _net_dns_same(const char *a, const char *b) {
  for (; *a != '\0' && *b != '\0'; a++, b++) {
    char ca = (*a >= 'A' && *a <= 'Z') ? (char)(*a - 'A' + 'a') : *a;
    char cb = (*b >= 'A' && *b <= 'Z') ? (char)(*b - 'A' + 'a') : *b;
    if (ca != cb) {
      return false;
    }
  }
  return *a == *b;
}

static _net_dns_lookup_t *_net_dns_find(net_dns_t *dns, uint32_t id) {
  for (size_t i = 0; id != 0 && i < NET_DNS_MAX_LOOKUPS; i++) {
    if (dns->lookups[i].id == id) {
      return &dns->lookups[i];
    }
  }
  return NULL;
}

static void _net_dns_close(_net_dns_lookup_t *lookup) {
  if (lookup->conn != NULL) {
    sys_iostream_close(lookup->conn);
    lookup->conn = NULL;
  }
}

static void _net_dns_end(_net_dns_lookup_t *lookup, net_dns_status_t status) {
  _net_dns_close(lookup);
  lookup->status = status;
  lookup->result.status = status;
  if (status != net_dns_status_done) {
    lookup->result.count = 0;
  }
}

// FNV-1a, 64 bits, without case: a collision is about one in 2^64, so a name's
// cache entry is its hash, not its 254 bytes
static uint64_t _net_dns_hash(const char *name) {
  uint64_t hash = 0xcbf29ce484222325ULL;
  for (; *name != '\0'; name++) {
    char c = (*name >= 'A' && *name <= 'Z') ? (char)(*name - 'A' + 'a') : *name;
    hash = (hash ^ (uint8_t)c) * 0x100000001b3ULL;
  }
  return hash;
}

// A name cached, and not expired, which it removes once it is
static _net_dns_entry_t *_net_dns_cached(net_dns_t *dns, const char *name,
                                         net_addr_family_t family) {
  uint64_t now = sys_timestamp_ms();
  uint64_t hash = _net_dns_hash(name);
  for (size_t i = 0; i < NET_DNS_CACHE_SIZE; i++) {
    _net_dns_entry_t *entry = &dns->cache[i];
    if (!entry->used) {
      continue;
    }
    if (now >= entry->expires_ms) {
      entry->used = false;
    } else if (entry->family == family && entry->hash == hash) {
      return entry;
    }
  }
  return NULL;
}

// Into a free entry, or else the one which expires first
static void _net_dns_cache(net_dns_t *dns, const _net_dns_lookup_t *lookup,
                           uint32_t ttl) {
  if (ttl == 0 || lookup->result.count == 0) {
    return;
  }
  ttl = ttl < NET_DNS_MAX_TTL_S ? ttl : NET_DNS_MAX_TTL_S;
  _net_dns_entry_t *entry = &dns->cache[0];
  for (size_t i = 0; i < NET_DNS_CACHE_SIZE; i++) {
    if (!dns->cache[i].used) {
      entry = &dns->cache[i];
      break;
    }
    if (dns->cache[i].expires_ms < entry->expires_ms) {
      entry = &dns->cache[i];
    }
  }
  entry->hash = _net_dns_hash(lookup->name);
  entry->used = true;
  entry->family = lookup->family;
  entry->count = lookup->result.count;
  memcpy(entry->addrs, lookup->result.addrs, sizeof(entry->addrs));
  entry->expires_ms = sys_timestamp_ms() + (uint64_t)ttl * 1000u;
}

// The next try, to the next server, with a new id and port: it waits its share
// of what's left of the lookup's time
static void _net_dns_send(net_dns_t *dns, _net_dns_lookup_t *lookup) {
  _net_dns_close(lookup);
  while (lookup->tries < NET_DNS_TRIES) {
    uint64_t now = sys_timestamp_ms();
    if (now >= lookup->deadline_ms) {
      _net_dns_end(lookup, net_dns_status_timeout);
      return;
    }
    const net_addr_t *server = &lookup->servers[lookup->tries % lookup->nservers];
    lookup->tries++;
    lookup->xid = (uint16_t)sys_random_uint32();
    size_t size = _net_dns_query(_net_dns_message, sizeof(_net_dns_message),
                                 lookup->xid, lookup->name,
                                 _net_dns_qtype(lookup->family));
    lookup->conn = net_open(net_proto_udp, server, NET_DNS_PORT, dns->timeout_ms);
    if (lookup->conn != NULL &&
        sys_iostream_write(lookup->conn, (char *)_net_dns_message, size) == size) {
      uint64_t left = lookup->deadline_ms - now;
      unsigned tries_left = NET_DNS_TRIES - lookup->tries + 1;
      lookup->try_ms = now + left / tries_left;
      return;
    }
    sys_debugf("net", "dns: couldn't send to a server");
    _net_dns_close(lookup);
  }
  _net_dns_end(lookup, net_dns_status_failed);
}

// Replies arrived, without waiting for more: other queries' are ignored
static void _net_dns_receive(net_dns_t *dns, _net_dns_lookup_t *lookup) {
  for (;;) {
    size_t len = sys_iostream_read(lookup->conn, (char *)_net_dns_message,
                                   sizeof(_net_dns_message));
    if (len == 0) {
      return;
    }
    uint32_t ttl = 0;
    switch (_net_dns_parse(_net_dns_message, len, lookup->xid, lookup->name,
                           _net_dns_qtype(lookup->family), lookup->result.addrs,
                           NET_DNS_MAX_ADDRS, &lookup->result.count, &ttl)) {
    case _net_dns_reply_ignore:
      continue;
    case _net_dns_reply_done:
      _net_dns_end(lookup, net_dns_status_done);
      _net_dns_cache(dns, lookup, ttl);
      return;
    case _net_dns_reply_notfound:
      _net_dns_end(lookup, net_dns_status_notfound);
      return;
    case _net_dns_reply_failed:
      // Another server may do better
      if (lookup->tries < NET_DNS_TRIES) {
        _net_dns_send(dns, lookup);
      } else {
        _net_dns_end(lookup, net_dns_status_failed);
      }
      return;
    }
  }
}

void _net_dns_poll(net_dns_t *dns) {
  if (!_net_dns_valid(dns)) {
    return;
  }
  for (size_t i = 0; i < NET_DNS_MAX_LOOKUPS; i++) {
    _net_dns_lookup_t *lookup = &dns->lookups[i];
    if (lookup->id == 0 || lookup->status != net_dns_status_pending) {
      continue;
    }
    _net_dns_receive(dns, lookup);
    uint64_t now = sys_timestamp_ms();
    if (lookup->status == net_dns_status_pending && now >= lookup->try_ms) {
      if (lookup->tries < NET_DNS_TRIES && now < lookup->deadline_ms) {
        _net_dns_send(dns, lookup);
      } else {
        _net_dns_end(lookup, net_dns_status_timeout);
      }
    }
  }
}

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

net_dns_t *net_dns_init(uint32_t timeout_ms) {
  if (!_net_dns_make_mutex()) {
    return NULL;
  }
  _net_dns_lock();
  net_dns_t *dns = &_net_dns_singleton;
  if (dns->active) {
    dns->refs++;
    _net_dns_unlock();
    return dns;
  }
  // A HID device still registered for the last stays this one's, and ids carry
  // on, so an event still queued from before isn't taken for a new lookup's
  hid_device_t *device = dns->device;
  uint32_t ids = dns->ids;
  *dns = (struct net_dns_t){0};
  dns->device = device;
  dns->ids = ids;
  dns->timeout_ms = timeout_ms != 0 ? timeout_ms : NET_DNS_DEFAULT_TIMEOUT_MS;
  dns->active = true;
  dns->refs = 1;
  _net_dns_unlock();
  return dns;
}

static void _net_dns_deinit(net_dns_t *dns) {
  if (!_net_dns_valid(dns) || --dns->refs > 0) {
    return;
  }
  for (size_t i = 0; i < NET_DNS_MAX_LOOKUPS; i++) {
    _net_dns_close(&dns->lookups[i]);
    dns->lookups[i].id = 0;
  }
  memset(dns->cache, 0, sizeof(dns->cache));
  dns->active = false;
}

///////////////////////////////////////////////////////////////////////////////
// METHODS

static bool _net_dns_set_server(net_dns_t *dns, size_t index,
                                const net_addr_t *addr) {
  if (!_net_dns_valid(dns) || index >= NET_DNS_MAX_SERVERS) {
    return false;
  }
  dns->set[index] = addr != NULL;
  if (addr != NULL) {
    dns->servers[index] = *addr;
  }
  return true;
}

static size_t _net_dns_servers(net_dns_t *dns, net_addr_t *addrs, size_t count) {
  if (!_net_dns_valid(dns)) {
    return 0;
  }
  net_addr_t servers[NET_DNS_MAX_SERVERS];
  size_t n = 0;
  for (size_t i = 0; i < NET_DNS_MAX_SERVERS; i++) {
    if (dns->set[i]) {
      servers[n++] = dns->servers[i];
    }
  }
  if (n == 0) {
    n = _net_dns_system_servers(servers, NET_DNS_MAX_SERVERS);
  }
  for (size_t i = 0; addrs != NULL && i < n && i < count; i++) {
    addrs[i] = servers[i];
  }
  return n;
}

static uint32_t _net_dns_start(net_dns_t *dns, const char *name,
                               net_addr_family_t family, bool quiet) {
  if (!_net_dns_valid(dns) || name == NULL ||
      (family != net_addr_family_v4 && family != net_addr_family_v6)) {
    return 0;
  }
  // Its length without a final dot, as the root's implied
  size_t len = strlen(name);
  len -= (len > 0 && name[len - 1] == '.');
  if (len == 0 || len > NET_DNS_MAX_NAME) {
    return 0;
  }
  _net_dns_lookup_t *lookup = NULL;
  for (size_t i = 0; i < NET_DNS_MAX_LOOKUPS && lookup == NULL; i++) {
    if (dns->lookups[i].id == 0) {
      lookup = &dns->lookups[i];
    }
  }
  if (lookup == NULL) {
    return 0;
  }

  *lookup = (_net_dns_lookup_t){0};
  memcpy(lookup->name, name, len);
  lookup->name[len] = '\0';
  lookup->family = family;
  lookup->quiet = quiet;
  dns->ids = dns->ids == UINT32_MAX ? 1 : dns->ids + 1;
  lookup->id = dns->ids;
  lookup->result.id = lookup->id;
  lookup->status = net_dns_status_pending;

  // An address, localhost, or a cached name, has its answer now
  net_addr_t addr;
  if (net_addr_parse(lookup->name, &addr) ||
      (_net_dns_same(lookup->name, "localhost") &&
       net_addr_parse(family == net_addr_family_v6 ? "::1" : "127.0.0.1", &addr))) {
    if (addr.family == family) {
      lookup->result.addrs[0] = addr;
      lookup->result.count = 1;
      _net_dns_end(lookup, net_dns_status_done);
    } else {
      _net_dns_end(lookup, net_dns_status_notfound);
    }
    return lookup->id;
  }
  _net_dns_entry_t *entry = _net_dns_cached(dns, lookup->name, family);
  if (entry != NULL) {
    lookup->result.count = entry->count;
    memcpy(lookup->result.addrs, entry->addrs, sizeof(entry->addrs));
    _net_dns_end(lookup, net_dns_status_done);
    return lookup->id;
  }

  // A name which won't make a query has no answer
  if (_net_dns_query(_net_dns_message, sizeof(_net_dns_message), 0,
                     lookup->name, _net_dns_qtype(family)) == 0) {
    lookup->id = 0;
    return 0;
  }
  lookup->deadline_ms = sys_timestamp_ms() + dns->timeout_ms;
  lookup->nservers = _net_dns_servers(dns, lookup->servers, NET_DNS_MAX_SERVERS);
  if (lookup->nservers == 0) {
    sys_debugf("net", "dns: no servers");
    _net_dns_end(lookup, net_dns_status_failed);
    return lookup->id;
  }
  _net_dns_send(dns, lookup);
  return lookup->id;
}

static net_dns_status_t _net_dns_response(net_dns_t *dns, uint32_t id,
                                          net_dns_result_t *result) {
  if (!_net_dns_valid(dns)) {
    return net_dns_status_idle;
  }
  _net_dns_poll(dns);
  _net_dns_lookup_t *lookup = _net_dns_find(dns, id);
  if (lookup == NULL) {
    return net_dns_status_idle;
  }
  net_dns_status_t status = lookup->status;
  if (status != net_dns_status_pending) {
    if (result != NULL) {
      *result = lookup->result;
    }
    lookup->id = 0; // reported once
  }
  return status;
}

static void _net_dns_cancel(net_dns_t *dns, uint32_t id) {
  if (!_net_dns_valid(dns)) {
    return;
  }
  _net_dns_lookup_t *lookup = _net_dns_find(dns, id);
  if (lookup != NULL) {
    _net_dns_close(lookup);
    lookup->id = 0;
  }
}

///////////////////////////////////////////////////////////////////////////////
// LOCKED

void net_dns_deinit(net_dns_t *dns) {
  _net_dns_lock();
  _net_dns_deinit(dns);
  _net_dns_unlock();
}

bool net_dns_set_server(net_dns_t *dns, size_t index, const net_addr_t *addr) {
  _net_dns_lock();
  bool ok = _net_dns_set_server(dns, index, addr);
  _net_dns_unlock();
  return ok;
}

size_t net_dns_servers(net_dns_t *dns, net_addr_t *addrs, size_t count) {
  _net_dns_lock();
  size_t n = _net_dns_servers(dns, addrs, count);
  _net_dns_unlock();
  return n;
}

uint32_t net_dns_lookup(net_dns_t *dns, const char *name,
                        net_addr_family_t family) {
  _net_dns_lock();
  uint32_t id = _net_dns_start(dns, name, family, false);
  _net_dns_unlock();
  return id;
}

uint32_t _net_dns_lookup_quiet(net_dns_t *dns, const char *name,
                               net_addr_family_t family) {
  _net_dns_lock();
  uint32_t id = _net_dns_start(dns, name, family, true);
  _net_dns_unlock();
  return id;
}

net_dns_status_t net_dns_response(net_dns_t *dns, uint32_t id,
                                  net_dns_result_t *result) {
  _net_dns_lock();
  net_dns_status_t status = _net_dns_response(dns, id, result);
  _net_dns_unlock();
  return status;
}

void net_dns_cancel(net_dns_t *dns, uint32_t id) {
  _net_dns_lock();
  _net_dns_cancel(dns, id);
  _net_dns_unlock();
}

bool net_dns_resolve(net_dns_t *dns, const char *name, net_addr_family_t family,
                     net_addr_t *addr) {
  if (addr == NULL) {
    return false;
  }
  uint32_t id = net_dns_lookup(dns, name, family);
  if (id == 0) {
    return false;
  }
  net_dns_result_t result;
  net_dns_status_t status;
  while ((status = net_dns_response(dns, id, &result)) == net_dns_status_pending) {
    sys_sleep_ms(NET_DNS_POLL_MS);
  }
  if (status != net_dns_status_done || result.count == 0) {
    return false;
  }
  *addr = result.addrs[0];
  return true;
}

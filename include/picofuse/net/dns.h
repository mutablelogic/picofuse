/**
 * @file dns.h
 * @brief DNS stub resolver.
 * @defgroup NetworkDNS DNS
 * @ingroup Network
 *
 * Looks up a host name's addresses by asking a recursive DNS server over UDP,
 * the same way on every platform: a Pico takes its servers from DHCP, and Linux
 * and macOS from `/etc/resolv.conf`, unless they're set with
 * net_dns_set_server().
 *
 * A lookup never waits: net_dns_lookup() starts one and returns its id, and
 * net_dns_response() reports its result, without waiting, once it's done. A
 * HID device from net_dns_register_hid() reports every result as an event
 * instead, and net_dns_resolve() waits for one. Each lookup is for one address
 * family. Answers are cached for as long as their TTL allows, and an address
 * written as one, or `localhost`, needs no query.
 *
 * @code
 * net_dns_t *dns = net_dns_init(0);
 * net_addr_t addr;
 * if (dns != NULL && net_dns_resolve(dns, "example.com", net_addr_family_v4, &addr)) {
 *   sys_iostream_t *conn = net_open(net_proto_tcp, &addr, 80, 2000);
 * }
 * @endcode
 *
 * It's thread-safe: lookups can be started on any thread, while another polls
 * its HID device.
 */
#pragma once
#include <picofuse/hid/device.h>
#include <picofuse/hid/event.h>
#include <picofuse/net/types.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief The DNS port. @ingroup NetworkDNS */
#define NET_DNS_PORT 53

/** @brief The most servers it asks, in turn. @ingroup NetworkDNS */
#ifndef NET_DNS_MAX_SERVERS
#define NET_DNS_MAX_SERVERS 2
#endif

/** @brief The most lookups waiting at once. @ingroup NetworkDNS */
#ifndef NET_DNS_MAX_LOOKUPS
#define NET_DNS_MAX_LOOKUPS 4
#endif

/** @brief The most names it remembers. @ingroup NetworkDNS */
#ifndef NET_DNS_CACHE_SIZE
#define NET_DNS_CACHE_SIZE 4
#endif

/** @brief The most addresses in a result. @ingroup NetworkDNS */
#define NET_DNS_MAX_ADDRS 2

/**
 * @brief The longest name, without its final dot: 253, DNS's own, unless it's set
 * lower, as each lookup waiting keeps its name.
 * @ingroup NetworkDNS
 */
#ifndef NET_DNS_MAX_NAME
#define NET_DNS_MAX_NAME 253
#endif

///////////////////////////////////////////////////////////////////////////////
// TYPES

/**
 * @brief The resolver: a singleton.
 * @ingroup NetworkDNS
 */
typedef struct net_dns_t net_dns_t;

/**
 * @brief Where a lookup is.
 * @ingroup NetworkDNS
 */
typedef enum {
  net_dns_status_idle = 0, ///< There's no such lookup.
  net_dns_status_pending,  ///< Its answer hasn't arrived yet.
  net_dns_status_done,     ///< It has addresses.
  net_dns_status_notfound, ///< The name, or an address of its family, isn't there.
  net_dns_status_failed,   ///< There's no server, or they couldn't answer.
  net_dns_status_timeout,  ///< No server answered in time.
} net_dns_status_t;

/**
 * @brief A lookup's result.
 * @ingroup NetworkDNS
 */
typedef struct {
  uint32_t id;                           ///< From net_dns_lookup().
  net_dns_status_t status;               ///< Never pending or idle.
  uint8_t count;                         ///< Addresses, when it's done.
  net_addr_t addrs[NET_DNS_MAX_ADDRS];   ///< The first count of them.
} net_dns_result_t;

/**
 * @brief The kind of a custom HID event from net_dns_register_hid()'s device -
 * see hid_custom_t.
 * @ingroup NetworkDNS
 */
typedef enum {
  net_dns_event_resolved = 1, ///< Its value is a net_dns_result_t.
} net_dns_event_t;

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

/**
 * @brief Start the resolver, or share it: there's one, which each caller of
 * this gets, and which stops with the last one's net_dns_deinit().
 * @ingroup NetworkDNS
 * @param timeout_ms How long a lookup waits for an answer, across all its
 * tries, or 0 for 3 seconds: the first caller's, if it's shared.
 * @return The resolver, shared by the net module too, as NTP looks up its
 * server's name with it.
 */
net_dns_t *net_dns_init(uint32_t timeout_ms);

/**
 * @brief Stop sharing the resolver, which stops once each net_dns_init() has
 * one: its lookups end, and its cache is emptied.
 * @ingroup NetworkDNS
 * @param dns From net_dns_init(), or NULL (a no-op).
 */
void net_dns_deinit(net_dns_t *dns);

///////////////////////////////////////////////////////////////////////////////
// METHODS

/**
 * @brief Set a server to ask, in place of the system's.
 * @ingroup NetworkDNS
 * @param dns From net_dns_init().
 * @param index Which, below NET_DNS_MAX_SERVERS.
 * @param addr Its address, or NULL to clear it.
 * @retval true It's set, or cleared: once all are cleared, the system's are
 * asked again.
 * @retval false A bad handle or index.
 */
bool net_dns_set_server(net_dns_t *dns, size_t index, const net_addr_t *addr);

/**
 * @brief The servers a lookup asks: those set, or else the system's.
 * @ingroup NetworkDNS
 * @param dns From net_dns_init().
 * @param addrs Filled in with up to @p count of them.
 * @param count Its size.
 * @return How many there are.
 */
size_t net_dns_servers(net_dns_t *dns, net_addr_t *addrs, size_t count);

/**
 * @brief Start looking up a name's addresses, without waiting.
 * @ingroup NetworkDNS
 * @param dns From net_dns_init().
 * @param name The host name, or an address written as one.
 * @param family Which family of addresses.
 * @return Its id, never 0; or 0 if the name won't do, or NET_DNS_MAX_LOOKUPS
 * are waiting already.
 *
 * A cached name, an address, or `localhost`, has its result at once, which
 * net_dns_response() or the HID device reports as for any other.
 */
uint32_t net_dns_lookup(net_dns_t *dns, const char *name,
                        net_addr_family_t family);

/**
 * @brief Check a lookup, without waiting.
 * @ingroup NetworkDNS
 * @param dns From net_dns_init().
 * @param id From net_dns_lookup().
 * @param result Its result, once it's ended, or NULL.
 * @return net_dns_status_pending while it's waiting; then how it ended, once;
 * and then net_dns_status_idle. With a HID device, results are its events
 * instead, and this reports net_dns_status_idle for them once they're queued.
 */
net_dns_status_t net_dns_response(net_dns_t *dns, uint32_t id,
                                  net_dns_result_t *result);

/**
 * @brief Stop a lookup, which then has no result.
 * @ingroup NetworkDNS
 * @param dns From net_dns_init().
 * @param id From net_dns_lookup().
 */
void net_dns_cancel(net_dns_t *dns, uint32_t id);

/**
 * @brief Look up a name's first address, and wait for it.
 * @ingroup NetworkDNS
 * @param dns From net_dns_init(), without a HID device.
 * @param name The host name, or an address written as one.
 * @param family Which family of addresses.
 * @param addr Set to its first address.
 * @retval true It's set.
 * @retval false It's not found, or couldn't be looked up.
 */
bool net_dns_resolve(net_dns_t *dns, const char *name, net_addr_family_t family,
                     net_addr_t *addr);

///////////////////////////////////////////////////////////////////////////////
// HID INTEGRATION

/**
 * @brief Register the resolver as a HID source, which reports each lookup's
 * result as an event.
 * @ingroup NetworkDNS
 * @param instance HID instance that owns the registration.
 * @param dns From net_dns_init(), which it doesn't own.
 * @param userdata Opaque user data retrievable via hid_device_userdata().
 * @return The device, or NULL if one's registered already.
 *
 * Each poll moves its lookups on, without waiting, and queues a
 * hid_event_type_custom event of kind net_dns_event_resolved for each which
 * ends: net_dns_event_result() reads it. hid_device_handle() returns @p dns.
 */
hid_device_t *net_dns_register_hid(hid_t *instance, net_dns_t *dns,
                                   void *userdata);

/**
 * @brief Read a result from an event of net_dns_register_hid()'s device.
 * @ingroup NetworkDNS
 * @param event Any HID event.
 * @param result Set to its result, or NULL to only check.
 * @retval true It's a net_dns_event_resolved event of that device, while it's
 * registered.
 * @retval false It's any other event, or NULL.
 */
bool net_dns_event_result(const hid_event_t *event, net_dns_result_t *result);

#ifdef __cplusplus
}
#endif

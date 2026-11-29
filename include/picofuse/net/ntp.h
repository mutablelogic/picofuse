/**
 * @file ntp.h
 * @brief Simple SNTP time client.
 * @defgroup NetworkNTP NTP
 * @ingroup Network
 *
 * NTP (Network Time Protocol) is how a device gets the current wall-clock
 * time from a server over the network, rather than relying on a
 * battery-backed RTC it may not have.
 *
 * A net_ntp_t identifies one NTP server. net_ntp_request() opens a
 * connection to it and sends one request, without waiting, and
 * net_ntp_response() checks for the reply, without waiting, until it
 * arrives or the timeout passes, and then closes the connection, so no
 * socket is held open between requests. net_ntp_read() does both, and
 * waits for the reply. This is a
 * plain SNTP client, not full NTP - it takes the server's transmit
 * timestamp directly rather than running NTP's own clock-offset/
 * round-trip-delay algorithm, which is enough for keeping a device's
 * clock roughly in sync but not for the sub-millisecond discipline full
 * NTP aims for.
 *
 * There's no built-in polling/retry interval here - request the time as
 * often as you want it re-checked, or use net_ntp_register_hid() for a
 * periodic HID source, which never waits in hid_poll().
 *
 * @code
 * net_addr_t server = net_addr_v4(162, 159, 200, 1); // time.cloudflare.com
 * net_ntp_t *ntp = net_ntp_init(&server, NET_NTP_PORT, 2000);
 * if (ntp != NULL) {
 *   sys_date_t date;
 *   if (net_ntp_read(ntp, &date)) {
 *     sys_date_set_now(&date);
 *   }
 *   net_ntp_deinit(ntp);
 * }
 * @endcode
 */
#pragma once
#include <picofuse/hid/device.h>
#include <picofuse/hid/event.h>
#include <picofuse/net/types.h>
#include <picofuse/sys/date.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @def NET_NTP_PORT
 * @ingroup NetworkNTP
 * @brief Standard NTP port.
 */
#define NET_NTP_PORT 123

/**
 * @def NET_NTP_DEFAULT_ADDR
 * @ingroup NetworkNTP
 * @brief Default NTP server address, as net_addr_v4() arguments - used by
 * net_ntp_init() when its own @p addr parameter is NULL.
 *
 * Defaults to time.cloudflare.com (162.159.200.1). Override at compile
 * time, for example: `-DNET_NTP_DEFAULT_ADDR="129,6,15,28"` (time.nist.gov).
 */
#ifndef NET_NTP_DEFAULT_ADDR
#define NET_NTP_DEFAULT_ADDR 162, 159, 200, 1
#endif

///////////////////////////////////////////////////////////////////////////////
// TYPES

/**
 * @brief Opaque handle identifying an SNTP server to query.
 * @ingroup NetworkNTP
 */
typedef struct net_ntp_t net_ntp_t;

/**
 * @brief The kind of a custom HID event from net_ntp_register_hid()'s
 * device - see hid_custom_t.
 * @ingroup NetworkNTP
 */
typedef enum {
  net_ntp_event_time = 1, ///< Its value is the sys_date_t the server sent.
} net_ntp_event_t;

/**
 * @brief Where a request is, from net_ntp_response().
 * @ingroup NetworkNTP
 */
typedef enum {
  net_ntp_status_idle = 0, ///< There's no request.
  net_ntp_status_pending,  ///< Its reply hasn't arrived yet.
  net_ntp_status_done,     ///< Its reply arrived: the date's set.
  net_ntp_status_failed,   ///< No reply in time, or one which won't do.
} net_ntp_status_t;

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

/** @name Lifecycle
 * @{ */

/**
 * @brief Identify an NTP server to query with net_ntp_read().
 * @ingroup NetworkNTP
 * @param addr Server address, or NULL to default to
 * time.cloudflare.com (162.159.200.1).
 * @param port Server port, or 0 to default to NET_NTP_PORT (123).
 * @param timeout_ms How long a request waits for its reply before giving
 * up, or 0 for 3 seconds.
 * @return Handle for net_ntp_read()/net_ntp_deinit(), or NULL if another
 * handle is already active - see net_ntp_t's own doc on why there's no
 * pool.
 */
net_ntp_t *net_ntp_init(const net_addr_t *addr, uint16_t port,
                        uint32_t timeout_ms);

/**
 * @brief Identify an NTP server by its name, which is looked up, with the
 * shared DNS resolver, as each request's sent.
 * @ingroup NetworkNTP
 * @param host The server's name, such as "pool.ntp.org", or an address
 * written as one.
 * @param port Server port, or 0 to default to NET_NTP_PORT (123).
 * @param timeout_ms How long a request waits for its reply, once its
 * server's found, or 0 for 3 seconds.
 * @return Handle, or NULL if another is already active, or the name won't
 * do.
 *
 * Its IPv4 address is looked up for every request, and is usually in the
 * resolver's cache, so a pool's servers change as their TTL allows. A
 * request is pending while its name's looked up, and fails if it isn't
 * found. See net_dns_init() on sharing the resolver.
 */
net_ntp_t *net_ntp_init_host(const char *host, uint16_t port,
                             uint32_t timeout_ms);

/**
 * @brief Release a handle from net_ntp_init(), and close a request's
 * connection.
 * @ingroup NetworkNTP
 * @param ntp Handle to release, or NULL (a no-op).
 */
void net_ntp_deinit(net_ntp_t *ntp);

/** @} */

///////////////////////////////////////////////////////////////////////////////
// METHODS

/** @name Methods
 * @{ */

/**
 * @brief Send the server a request for the time, without waiting for its
 * reply.
 * @ingroup NetworkNTP
 * @param ntp Handle from net_ntp_init().
 * @retval true It's sent, or its server's name is being looked up:
 * net_ntp_response() reports its reply.
 * @retval false @p ntp was NULL, a request's already waiting, or a
 * connection couldn't be opened or the request sent.
 */
bool net_ntp_request(net_ntp_t *ntp);

/**
 * @brief Check for a request's reply, without waiting.
 * @ingroup NetworkNTP
 * @param ntp Handle from net_ntp_init().
 * @param date Set to the server's time (UTC - tzoffset is always 0) when
 * it's done, or NULL.
 * @return net_ntp_status_pending until its reply arrives, or the timeout
 * given to net_ntp_init() passes; then net_ntp_status_done or
 * net_ntp_status_failed, once, and the connection's closed; and
 * net_ntp_status_idle when there's no request.
 */
net_ntp_status_t net_ntp_response(net_ntp_t *ntp, sys_date_t *date);

/**
 * @brief Query the server for the current time, and wait for its reply.
 * @ingroup NetworkNTP
 * @param ntp Handle from net_ntp_init().
 * @param date Set to the server's reported time (UTC - tzoffset is
 * always 0) on success. Left untouched on failure.
 * @retval true @p date was filled in.
 * @retval false @p ntp or @p date was NULL, a request was already
 * waiting, a connection couldn't be opened, the request couldn't be sent,
 * or no reply arrived within the timeout given to net_ntp_init().
 *
 * net_ntp_request(), then net_ntp_response() until it's done: it blocks for
 * up to that timeout. Safe to call repeatedly on the same handle.
 */
bool net_ntp_read(net_ntp_t *ntp, sys_date_t *date);

/** @} */

///////////////////////////////////////////////////////////////////////////////
// HID INTEGRATION

/** @name HID Integration
 * @{ */

/**
 * @brief Register an NTP connection as a polling HID time source.
 * @ingroup NetworkNTP
 * @param instance HID instance that owns the registration.
 * @param ntp Handle from net_ntp_init(). Not owned by this registration -
 * net_ntp_deinit() is still the caller's own responsibility, the same
 * non-owning relationship hid_register_wifi() has with its own hw_wifi_t.
 * @param polling_interval_ms Polling interval in milliseconds. Passing 0
 * uses a default interval of one hour - frequent enough to notice clock
 * drift, infrequent enough not to hammer the server.
 * @param userdata Opaque user data retrievable via hid_device_userdata()
 * on the returned device.
 * @return Registered HID device descriptor, or NULL on failure (@p ntp
 * was NULL, or an NTP HID source is already registered - see below).
 *
 * Publishes a hid_event_type_custom event of kind net_ntp_event_time, whose
 * value is the sys_date_t (net_ntp_event_date() reads it), whenever the
 * reported time has changed since the last (to whole-second resolution). It never waits in
 * hid_poll(): it sends a request when one's due, and looks for its reply on
 * later polls. A failed request is retried after 10 seconds; a successful
 * one waits @p polling_interval_ms. hid_device_handle() returns @p ntp. A
 * singleton, not a pool, matching net_ntp_t's own reasoning - only one
 * registration can be active at a time.
 */
hid_device_t *net_ntp_register_hid(hid_t *instance, net_ntp_t *ntp,
                                   uint32_t polling_interval_ms,
                                   void *userdata);

/**
 * @brief Read the time from an event of net_ntp_register_hid()'s device.
 * @ingroup NetworkNTP
 * @param event Any HID event.
 * @param date Set to the server's time (UTC - tzoffset is always 0), or
 * NULL to only check.
 * @retval true It's a net_ntp_event_time event of that device, while it's
 * registered.
 * @retval false It's any other event, or NULL.
 */
bool net_ntp_event_date(const hid_event_t *event, sys_date_t *date);

/** @} */

#ifdef __cplusplus
}
#endif

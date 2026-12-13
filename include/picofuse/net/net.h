/**
 * @file net.h
 * @brief TCP/UDP network sockets.
 * @ingroup Network
 *
 * Every socket - an outgoing connection from net_open(), or an incoming
 * one accepted by net_listener_init() - is a plain sys_iostream_t
 * (picofuse/sys/io.h): reading, writing, closing, and readiness
 * notification all go through the generic sys_iostream_read()/_write()/
 * _close()/_set_callback() rather than socket-specific equivalents.
 *
 * net_open() connects out to a remote host - TCP or UDP.
 *
 * net_listener_init() accepts incoming traffic - TCP or UDP - and is
 * callback-driven, like every other asynchronous source in picofuse
 * (hw_gpio_set_callback(), sys_iostream_set_callback(),
 * hw_wifi_set_callback(), ...): it returns immediately with a
 * net_listener_t, and @p callback fires from then on with a stream to
 * read/write, plus the remote address it's with:
 * - For @ref net_proto_tcp, once per accepted connection - @p conn is a
 *   genuine long-lived stream for that connection's whole lifetime.
 * - For @ref net_proto_udp, once per received datagram - @p conn is a
 *   short-lived stream good for exactly one sys_iostream_read() (that
 *   datagram's payload) and, if a reply is wanted, one
 *   sys_iostream_write() back to the same sender, then
 *   sys_iostream_close(). This is what a DNS or DHCP server (answering
 *   arbitrary, not-yet-known clients) is built on, since it needs
 *   per-datagram addressing rather than one fixed peer.
 *
 * @code
 * // TCP or UDP server - same shape either way
 * static void on_accept(net_listener_t *listener, sys_iostream_t *conn,
 *                       const net_addr_t *remote, uint16_t remote_port,
 *                       void *userdata) {
 *   char buf[512];
 *   size_t n = sys_iostream_read(conn, buf, sizeof(buf));
 *   size_t reply_len = my_handle_request(buf, n, ...);
 *   sys_iostream_write(conn, buf, reply_len);
 *   sys_iostream_close(conn);
 * }
 *
 * net_addr_t any = net_addr_v4_any();
 * net_listener_t *dns =
 *     net_listener_init(net_proto_udp, &any, 53, on_accept, NULL);
 * @endcode
 */
#pragma once
#include <picofuse/hid/device.h>
#include <picofuse/hid/event.h>
#include <picofuse/net/types.h>
#include <picofuse/sys/io.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

///////////////////////////////////////////////////////////////////////////////
// ADDRESSES

/** @name Addresses
 * @{ */

/**
 * @brief Build an IPv4 address from four octets.
 * @ingroup Network
 */
net_addr_t net_addr_v4(uint8_t a, uint8_t b, uint8_t c, uint8_t d);

/**
 * @brief The IPv4 "any" address (0.0.0.0), for binding to all interfaces.
 * @ingroup Network
 */
net_addr_t net_addr_v4_any(void);

/**
 * @brief Build an IPv6 address from sixteen bytes.
 * @ingroup Network
 * @param bytes Address bytes, network byte order. Must point to at least
 * 16 bytes.
 */
net_addr_t net_addr_v6(const uint8_t bytes[16]);

/**
 * @brief The IPv6 "any" address (::), for binding to all interfaces.
 * @ingroup Network
 */
net_addr_t net_addr_v6_any(void);

/**
 * @brief Format an address as a human-readable string.
 * @ingroup Network
 * @param addr Address to format.
 * @param buf Destination buffer.
 * @param buf_size Size of @p buf in bytes.
 * @return Number of characters that would have been written to @p buf, not
 * counting the null terminator, same truncation semantics as
 * sys_sprintf().
 */
size_t net_addr_to_string(const net_addr_t *addr, char *buf, size_t buf_size);

/**
 * @brief Parse an address written as one: IPv4's dotted quad, or IPv6's
 * colon-separated groups, with at most one "::", and maybe a dotted quad last.
 * @ingroup Network
 * @param str The text.
 * @param addr Set to the address.
 * @retval true It's an address.
 * @retval false It isn't, or either is NULL.
 */
bool net_addr_parse(const char *str, net_addr_t *addr);

/** @} */

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

/** @name Lifecycle
 * @{ */

/**
 * @def NET_OPEN_DEFAULT_TIMEOUT_MS
 * @ingroup Network
 * @brief Default connection timeout used by net_open() when its own
 * @p timeout_ms is 0.
 */
#define NET_OPEN_DEFAULT_TIMEOUT_MS (30 * 1000)

/**
 * @brief Open a connection to a remote host.
 * @ingroup Network
 * @param proto Transport protocol.
 * @param addr Remote address to connect to.
 * @param port Remote port to connect to.
 * @param timeout_ms How long to wait for the connection to establish, or
 * 0 to default to NET_OPEN_DEFAULT_TIMEOUT_MS. Not consulted for
 * @ref net_proto_udp - "connecting" a UDP socket just records a default
 * peer locally, with no handshake to wait for.
 * @return An open stream, or NULL on failure (connection refused, timed
 * out, or no route). Blocks until connected or the attempt fails.
 *
 * For @ref net_proto_udp this "connects" the socket to a single remote
 * address: every subsequent sys_iostream_write() sends to it, and
 * sys_iostream_read() only ever returns datagrams from it. Use
 * net_listener_init() instead for a UDP socket that receives from arbitrary,
 * not-yet-known peers.
 */
sys_iostream_t *net_open(net_proto_t proto, const net_addr_t *addr,
                         uint16_t port, uint32_t timeout_ms);

/**
 * @brief Start listening for incoming connections or datagrams.
 * @ingroup Network
 * @param proto Transport protocol.
 * @param addr Local address to bind to (see net_addr_v4_any()/
 * net_addr_v6_any() to bind to all interfaces).
 * @param port Local port to bind to.
 * @param callback Called for each accepted connection or received
 * datagram (see @ref net_proto_t), for as long as the listener stays open;
 * or NULL, for each to be an event of net_register_hid()'s device instead.
 * @param userdata Opaque pointer passed through to @p callback.
 * @return A listener handle, or NULL on failure (for example, the port is
 * already in use, @ref NET_LISTENER_CAPACITY listeners are already
 * open, or @p callback is NULL and there's no net_register_hid() device).
 *
 * Without a callback, each connection is a net_event_accepted event, and
 * nothing waits: see net_register_hid(). Up to @ref NET_ACCEPT_QUEUE wait
 * for a poll to queue them, and any more are closed.
 */
net_listener_t *net_listener_init(net_proto_t proto, const net_addr_t *addr,
                                  uint16_t port, net_accept_callback_t callback,
                                  void *userdata);

/**
 * @brief Stop listening and release a listener.
 * @ingroup Network
 * @param listener The listener to close, or NULL (a no-op). Streams
 * already handed to @p callback are unaffected - see its own doc.
 */
void net_listener_deinit(net_listener_t *listener);

/** @} */

///////////////////////////////////////////////////////////////////////////////
// HID INTEGRATION

/** @name Events
 * Connecting, accepting and reading without waiting: each is an event of
 * one HID device, which net_register_hid() registers.
 * @{ */

/**
 * @def NET_CONNECT_CAPACITY
 * @ingroup Network
 * @brief Connections net_connect() can be making at once.
 */
#ifndef NET_CONNECT_CAPACITY
#define NET_CONNECT_CAPACITY 4
#endif

/**
 * @def NET_ACCEPT_QUEUE
 * @ingroup Network
 * @brief Connections a listener without a callback keeps until a poll
 * queues them as events.
 */
#ifndef NET_ACCEPT_QUEUE
#define NET_ACCEPT_QUEUE 4
#endif

/**
 * @def NET_WATCH_CAPACITY
 * @ingroup Network
 * @brief Streams net_watch() can watch at once.
 */
#ifndef NET_WATCH_CAPACITY
#define NET_WATCH_CAPACITY 8
#endif

/**
 * @brief The kind of a custom HID event from net_register_hid()'s device.
 * @ingroup Network
 */
typedef enum {
  net_event_connected = 1, ///< net_connect() ended: net_event_connection()
  net_event_accepted,      ///< A listener accepted one: net_event_accept()
  net_event_readable,      ///< A watched stream can be read: net_event_ready()
} net_event_t;

/**
 * @brief How a net_connect() ended, from a net_event_connected event.
 * @ingroup Network
 */
typedef struct {
  uint32_t id;    ///< From net_connect()
  bool connected; ///< Its stream's net_event_take_stream()'s, or it failed
} net_connection_t;

/**
 * @brief A connection a listener accepted, or a datagram it received, from
 * a net_event_accepted event.
 * @ingroup Network
 */
typedef struct {
  net_listener_t *listener; ///< From net_listener_init(), without a callback
  net_addr_t remote;        ///< The peer's address
  uint16_t remote_port;     ///< The peer's port
} net_accept_t;

/**
 * @brief Register the net module's HID device, whose events are connections
 * made, connections accepted, and streams which can be read.
 * @ingroup Network
 * @param instance HID instance that owns the registration.
 * @param userdata Opaque user data retrievable via hid_device_userdata().
 * @return The device, or NULL if it's registered already.
 *
 * Each poll queues a hid_event_type_custom event, of a kind in
 * @ref net_event_t, for each net_connect() which has ended, each
 * connection or datagram a listener without a callback has accepted, and
 * each watched stream with something to read; none waits. A connected or
 * accepted stream is its event's: net_event_take_stream() takes it, or it's
 * closed as the event's freed. When the HID queue is full, a connection is
 * closed: a net_connect() then reports it failed, and an accepted one's
 * dropped. Once it's deregistered, connections being made are stopped.
 */
hid_device_t *net_register_hid(hid_t *instance, void *userdata);

/**
 * @brief Start connecting to a remote host, without waiting.
 * @ingroup Network
 * @param proto Transport protocol.
 * @param addr Remote address to connect to.
 * @param port Remote port to connect to.
 * @param timeout_ms How long it may take, or 0 for
 * NET_OPEN_DEFAULT_TIMEOUT_MS.
 * @return Its id, never 0; or 0 if there's no net_register_hid() device,
 * @ref NET_CONNECT_CAPACITY are being made already, or it failed at once.
 *
 * How it ends is a net_event_connected event: net_event_connection()
 * reads it. A UDP stream is made at once, and reported on the next poll.
 */
uint32_t net_connect(net_proto_t proto, const net_addr_t *addr, uint16_t port,
                     uint32_t timeout_ms);

/**
 * @brief Stop making a connection, which then has no event.
 * @ingroup Network
 * @param id From net_connect(), or one which has ended (a no-op).
 */
void net_connect_cancel(uint32_t id);

/**
 * @brief Watch a stream from net_connect(), net_open() or a TCP listener:
 * a net_event_readable event is queued once there's something to read, or
 * it's ended, and again each time more arrives after a poll.
 * @ingroup Network
 * @param stream The stream, which takes over its readiness callback.
 * @retval true It's watched: an event's queued straight away, for whatever
 * arrived before.
 * @retval false It's NULL, can't be watched, as a datagram from a UDP
 * listener can't, or @ref NET_WATCH_CAPACITY are watched already.
 *
 * Closing it stops watching it. An event can come for a stream closed
 * since, so a consumer checks it's one of its own.
 */
bool net_watch(sys_iostream_t *stream);

/**
 * @brief Stop watching a stream, which keeps no readiness callback.
 * @ingroup Network
 * @param stream From net_watch(), or one not watched (a no-op).
 */
void net_unwatch(sys_iostream_t *stream);

/**
 * @brief Read how a net_connect() ended, from an event of
 * net_register_hid()'s device.
 * @ingroup Network
 * @param event Any HID event.
 * @param connection Set to how it ended, or NULL to only check.
 * @retval true It's a net_event_connected event of that device.
 * @retval false It's any other event, or NULL.
 */
bool net_event_connection(const hid_event_t *event,
                          net_connection_t *connection);

/**
 * @brief Read a connection or datagram a listener accepted, from an event
 * of net_register_hid()'s device.
 * @ingroup Network
 * @param event Any HID event.
 * @param accept Set to it, or NULL to only check.
 * @retval true It's a net_event_accepted event of that device.
 * @retval false It's any other event, or NULL.
 */
bool net_event_accept(const hid_event_t *event, net_accept_t *accept);

/**
 * @brief Read which watched stream can be read, from an event of
 * net_register_hid()'s device.
 * @ingroup Network
 * @param event Any HID event.
 * @return The stream, which may have been closed since; or NULL if it's
 * any other event.
 */
sys_iostream_t *net_event_ready(const hid_event_t *event);

/**
 * @brief Take the stream from a net_event_connected or net_event_accepted
 * event, which then doesn't close it.
 * @ingroup Network
 * @param event An event of net_register_hid()'s device.
 * @return The stream, the caller's to close; or NULL if it has none, as a
 * connection which failed hasn't, or it's been taken.
 */
sys_iostream_t *net_event_take_stream(hid_event_t *event);

/** @} */

///////////////////////////////////////////////////////////////////////////////
// POLLING

/** @name Polling
 * @{ */

/**
 * @brief Service every network subsystem that needs periodic attention.
 * @ingroup Network
 * @return true if anything was actually serviced this call.
 *
 * Call this regularly from the application's own main loop, alongside
 * pix_poll()/HID polling - one call point for the whole network module,
 * rather than a separate poll per subsystem. Currently drives the active
 * MQTT connection, if any (see net_mqtt_init()) - including actually
 * sending whatever net_mqtt_publish() has staged (see its own doc on
 * why sending happens here rather than synchronously in that call).
 * net_mqtt_t and friends have no public poll of their own; net_open()/
 * net_listener_init() need none, being callback-driven already (see this
 * file's own doc).
 */
bool net_poll(void);

/** @} */

#ifdef __cplusplus
}
#endif

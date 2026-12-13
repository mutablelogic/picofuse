#pragma once
#include <picofuse/net.h>
#include <picofuse/hid.h>
#include <stdbool.h>

/** @brief The net module's one lock, shared by its singletons (lock.c): not
 * recursive, and held only for short work. */
void _net_sync_shared_lock(void);
void _net_sync_shared_unlock(void);

/** @brief The watched streams' lock (lock.c), taken after the shared one if
 * both are: closing a stream takes it, and a stream can be closed with the
 * shared one held. */
void _net_watch_lock(void);
void _net_watch_unlock(void);

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

/** @brief Services the active net_mqtt_t singleton, if any - called from
 * net_poll() (poll.c). Not part of the public API - see net_mqtt_t's own
 * doc on why there's no public net_mqtt_poll().
 * @return true if a handle was active and got a chance to process
 * whatever was pending.
 */
bool _net_mqtt_poll(void);

///////////////////////////////////////////////////////////////////////////////
// HID DEVICE (hid.c), AND WHAT EACH BACKEND GIVES IT

/** @brief net_register_hid()'s device, or NULL: with the shared lock held. */
hid_device_t *_net_hid_device(void);

/** @brief Queues how a net_connect() ended, with its stream, or NULL if it
 * failed. With the shared lock held.
 * @return false if there's no room: the stream's closed already. */
bool _net_hid_queue_connection(hid_device_t *device, uint32_t id,
                               sys_iostream_t *stream);

/** @brief Queues a connection or datagram a listener accepted. With the shared
 * lock held.
 * @return false if there's no room: the stream's closed already. */
bool _net_hid_queue_accept(hid_device_t *device, net_listener_t *listener,
                           sys_iostream_t *stream, const net_addr_t *remote,
                           uint16_t remote_port);

/** @brief A stream's closing, so it's no longer watched. Without the lock. */
void _net_watch_closed(sys_iostream_t *stream);

/** @brief Moves connections being made on, and queues each which ends. With
 * the shared lock held. @return true if any was queued. */
bool _net_connect_poll(hid_device_t *device);

/** @brief Stops every connection being made. With the shared lock held. */
void _net_connect_cancel_all(void);

/** @brief Queues what listeners without a callback have accepted. With the
 * shared lock held. @return true if any was queued. */
bool _net_listener_poll(hid_device_t *device);

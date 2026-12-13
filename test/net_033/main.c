#include <picofuse/hid.h>
#include <picofuse/hw.h>
#include <picofuse/net.h>
#include <picofuse/sys.h>
#include <string.h>
#include <test/test.h>

// Sockets without waiting, as events of net_register_hid()'s device, over the
// loopback: a connection made and one accepted, whose streams are taken and
// watched with hid_register_iostream(), a ping and its pong, the peer's end, a port nothing listens on, a
// connection cancelled, an accepted one whose event's freed with its stream,
// UDP, and the device only once. No hid_poll() waits. On a Pico, it's lwIP's
// loopback interface, which needs no network joined. Skips where there's no
// real net backend.

#define NET_033_PORT 17833
#define NET_033_CLOSED_PORT 17834
#define NET_033_WAIT_MS (5 * 1000)
#define NET_033_POLL_MS 5
#define NET_033_SLOW_MS 50

static sys_event_queue_t *g_queue;
static hid_t *g_hid;
static uint64_t g_slowest;

// The next event, polled for, or NULL in time
static hid_event_t *_next(void) {
  uint64_t start = sys_timestamp_ms();
  while (sys_timestamp_ms() - start < NET_033_WAIT_MS) {
    uint64_t before = sys_timestamp_ms();
    hid_poll(g_hid);
    uint64_t took = sys_timestamp_ms() - before;
    g_slowest = took > g_slowest ? took : g_slowest;
    hid_event_t *event = (hid_event_t *)sys_event_queue_try_pop(g_queue);
    if (event != NULL) {
      return event;
    }
    sys_sleep_ms(NET_033_POLL_MS);
  }
  return NULL;
}

// The next of the net device's events: a watched stream's readable events are
// skipped, as one can still be queued once the stream's been read to its end
static hid_event_t *_next_net(void) {
  hid_event_t *event = _next();
  while (event != NULL && event->type == hid_event_type_iostream) {
    hid_event_free(event);
    event = _next();
  }
  return event;
}

// How the connection with an id ended: its stream, or NULL if it failed
static sys_iostream_t *_connected(uint32_t id) {
  hid_event_t *event = _next_net();
  net_connection_t connection;
  test_assert(event != NULL && net_event_connection(event, &connection));
  test_assert(connection.id == id);
  sys_iostream_t *stream = net_event_take_stream(event);
  test_assert(connection.connected == (stream != NULL));
  test_assert(net_event_take_stream(event) == NULL); // taken
  hid_event_free(event);
  return stream;
}

// The userdata each listener without a callback has, which its connections carry
static int _listener_userdata;

// A connection a listener accepted, taken, or left with its event
static sys_iostream_t *_accepted(net_listener_t *listener, bool take) {
  hid_event_t *event = _next_net();
  net_accept_t accept;
  test_assert(event != NULL && net_event_accept(event, &accept));
  test_assert(accept.listener == listener && accept.remote_port != 0);
  test_assert(accept.userdata == &_listener_userdata);
  test_assert(accept.remote.family == net_addr_family_v4 &&
              accept.remote.addr.v4[0] == 127);
  sys_iostream_t *stream = take ? net_event_take_stream(event) : NULL;
  test_assert(!take || stream != NULL);
  hid_event_free(event);
  return stream;
}

// A stream watched with hid_register_iostream()
static hid_device_t *_watch(sys_iostream_t *stream) {
  hid_device_t *device = hid_register_iostream(g_hid, stream, NULL);
  test_assert(device != NULL);
  return device;
}

// Its device's deregistered before it's closed, as that detaches its callback
static void _close(sys_iostream_t *stream, hid_device_t *device) {
  test_assert(hid_deregister(g_hid, device));
  sys_iostream_close(stream);
}

// Which watched stream an event says can be read, or NULL
static sys_iostream_t *_ready(const hid_event_t *event) {
  if (event->type != hid_event_type_iostream || !hid_event_current(event)) {
    return NULL;
  }
  return (sys_iostream_t *)hid_device_handle(event->device);
}

// Reads n bytes from a watched stream, an event at a time
static void _read(sys_iostream_t *stream, char *buf, size_t n) {
  size_t got = 0;
  while (got < n) {
    hid_event_t *event = _next();
    test_assert(event != NULL);
    sys_iostream_t *ready = _ready(event);
    hid_event_free(event);
    if (ready == stream) {
      got += sys_iostream_read(stream, buf + got, n - got);
    }
  }
}

// Waits for a watched stream's end, an event at a time
static void _ended(sys_iostream_t *stream) {
  char c;
  while (!sys_iostream_eof(stream) || sys_iostream_read(stream, &c, 1) > 0) {
    hid_event_t *event = _next();
    test_assert(event != NULL);
    hid_event_free(event);
  }
}

// Whether there's a backend: nothing connects to it
static void _probe(net_listener_t *listener, sys_iostream_t *conn,
                   const net_addr_t *remote, uint16_t remote_port, void *userdata) {
  (void)listener;
  (void)remote;
  (void)remote_port;
  (void)userdata;
  sys_iostream_close(conn);
}

test_main_hw(0) {
  net_addr_t loopback = net_addr_v4(127, 0, 0, 1);

  // Whether there's a backend at all
  net_listener_t *probe =
      net_listener_init(net_proto_tcp, &loopback, NET_033_PORT, _probe, NULL);
  if (probe == NULL) {
    sys_printf("[net_033] no real net backend on this platform\n");
    return;
  }
  net_listener_deinit(probe);

  // Not without the device
  test_assert(net_connect(net_proto_tcp, &loopback, NET_033_PORT, 0) == 0);
  test_assert(net_listener_init(net_proto_tcp, &loopback, NET_033_PORT, NULL,
                                &_listener_userdata) == NULL);

  g_queue = sys_event_queue_init(8);
  g_hid = hid_init(g_queue);
  test_assert(g_queue != NULL && g_hid != NULL);
  hid_device_t *device = net_register_hid(g_hid, NULL);
  test_assert(device != NULL);
  test_assert(net_register_hid(g_hid, NULL) == NULL); // there's one

  // A connection made, and the one accepted, each taken and watched
  net_listener_t *listener =
      net_listener_init(net_proto_tcp, &loopback, NET_033_PORT, NULL,
                        &_listener_userdata);
  test_assert(listener != NULL);
  uint32_t id = net_connect(net_proto_tcp, &loopback, NET_033_PORT, 0);
  test_assert(id != 0);
  sys_iostream_t *client = _connected(id);
  test_assert(client != NULL);
  sys_iostream_t *server = _accepted(listener, true);
  hid_device_t *client_device = _watch(client);
  hid_device_t *server_device = _watch(server);

  // A ping and its pong
  char buf[4];
  test_assert(sys_iostream_write(client, "ping", 4) == 4);
  _read(server, buf, sizeof(buf));
  test_assert(memcmp(buf, "ping", 4) == 0);
  test_assert(sys_iostream_write(server, "pong", 4) == 4);
  _read(client, buf, sizeof(buf));
  test_assert(memcmp(buf, "pong", 4) == 0);

  // The client's end, which the server's told of
  _close(client, client_device);
  _ended(server);
  _close(server, server_device);
  sys_printf("[net_033] connected, accepted, ping and pong, ended\n");

  // An accepted connection whose event's freed is closed, as its peer sees
  id = net_connect(net_proto_tcp, &loopback, NET_033_PORT, 0);
  client = _connected(id);
  test_assert(client != NULL);
  client_device = _watch(client);
  test_assert(_accepted(listener, false) == NULL);
  _ended(client);
  _close(client, client_device);
  net_listener_deinit(listener);

  // A port nothing listens on, which fails
  id = net_connect(net_proto_tcp, &loopback, NET_033_CLOSED_PORT, 2000);
  test_assert(id != 0 && _connected(id) == NULL);

  // Cancelled, so it has no event; then UDP, which connects at once
  uint32_t cancelled = net_connect(net_proto_tcp, &loopback, NET_033_CLOSED_PORT, 0);
  test_assert(cancelled != 0);
  net_connect_cancel(cancelled);
  id = net_connect(net_proto_udp, &loopback, NET_033_PORT, 0);
  test_assert(id != 0);
  client = _connected(id); // not the cancelled one's
  test_assert(client != NULL);
  sys_iostream_close(client);

  // At most NET_CONNECT_CAPACITY at once, all stopped with the device
  for (size_t i = 0; i < NET_CONNECT_CAPACITY; i++) {
    test_assert(net_connect(net_proto_tcp, &loopback, NET_033_CLOSED_PORT, 0) != 0);
  }
  test_assert(net_connect(net_proto_tcp, &loopback, NET_033_CLOSED_PORT, 0) == 0);
  hid_deregister(g_hid, device);
  test_assert(net_connect(net_proto_tcp, &loopback, NET_033_CLOSED_PORT, 0) == 0);

  sys_printf("[net_033] slowest hid_poll %u ms\n", (unsigned)g_slowest);
  test_assert(g_slowest < NET_033_SLOW_MS);
  hid_deinit(g_hid);
  sys_event_queue_deinit(g_queue);
}

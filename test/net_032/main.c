#include <picofuse/net.h>
#include <picofuse/sys.h>
#include <test/test.h>

// Closing from a callback, on the thread which calls it (#117): a TCP listener
// and a UDP one which deinitialize themselves from their accept callback, and a
// connection which closes itself from its read callback while the peer's still
// connected. Each would wait on its own thread. Once each is done, the port can
// be listened on again, so the socket's closed. Skips where there's no real net
// backend.

#define NET_032_PORT 17832
#define NET_032_WAIT_MS (5 * 1000)
#define NET_032_POLL_MS 20

static sys_atomic_t g_done;

// Waits for g_done to be set, and clears it
static bool _wait_done(void) {
  uint64_t start = sys_timestamp_ms();
  while (sys_atomic_get(&g_done) == 0 && sys_timestamp_ms() - start < NET_032_WAIT_MS) {
    sys_sleep_ms(NET_032_POLL_MS);
  }
  bool done = sys_atomic_get(&g_done) != 0;
  sys_atomic_set(&g_done, 0);
  return done;
}

// A client connection, retried while the listener's thread starts
static sys_iostream_t *_connect(net_proto_t proto, const net_addr_t *addr) {
  sys_iostream_t *client = NULL;
  uint64_t start = sys_timestamp_ms();
  while (client == NULL && sys_timestamp_ms() - start < NET_032_WAIT_MS) {
    client = net_open(proto, addr, NET_032_PORT, 0);
    if (client == NULL) {
      sys_sleep_ms(NET_032_POLL_MS);
    }
  }
  return client;
}

// Reads n bytes, or fewer if they don't arrive in time
static size_t _read(sys_iostream_t *s, char *buf, size_t n) {
  size_t got = 0;
  uint64_t start = sys_timestamp_ms();
  while (got < n && sys_timestamp_ms() - start < NET_032_WAIT_MS) {
    got += sys_iostream_read(s, buf + got, n - got);
    if (got < n) {
      sys_sleep_ms(NET_032_POLL_MS);
    }
  }
  return got;
}

///////////////////////////////////////////////////////////////////////////////
// A LISTENER WHICH DEINITIALIZES ITSELF

static void _accept_once(net_listener_t *listener, sys_iostream_t *conn,
                         const net_addr_t *remote, uint16_t remote_port, void *userdata) {
  (void)remote;
  (void)remote_port;
  (void)userdata;
  sys_iostream_close(conn);
  net_listener_deinit(listener); // from its own thread
  sys_atomic_set(&g_done, 1);
}

static void _listener_once(net_proto_t proto, const net_addr_t *loopback) {
  net_listener_t *listener =
      net_listener_init(proto, loopback, NET_032_PORT, _accept_once, NULL);
  test_assert(listener != NULL);
  sys_iostream_t *client = _connect(proto, loopback);
  test_assert(client != NULL);
  test_assert(sys_iostream_write(client, "ping", 4) == 4);
  test_assert(_wait_done());
  sys_iostream_close(client);
}

///////////////////////////////////////////////////////////////////////////////
// A CONNECTION WHICH CLOSES ITSELF

static void _on_read(sys_iostream_t *conn, sys_iostream_mode_t event, void *userdata) {
  (void)event;
  (void)userdata;
  char buf[4];
  if (_read(conn, buf, sizeof(buf)) == sizeof(buf) && memcmp(buf, "ping", 4) == 0) {
    sys_iostream_write(conn, "pong", 4);
    sys_iostream_close(conn); // from its own thread, mid-loop
    sys_atomic_set(&g_done, 1);
  }
}

static void _accept_watch(net_listener_t *listener, sys_iostream_t *conn,
                          const net_addr_t *remote, uint16_t remote_port, void *userdata) {
  (void)listener;
  (void)remote;
  (void)remote_port;
  (void)userdata;
  test_assert(sys_iostream_set_callback(conn, _on_read, NULL));
}

///////////////////////////////////////////////////////////////////////////////

test_main_sys(0) {
  net_addr_t loopback = net_addr_v4(127, 0, 0, 1);

  // Whether there's a backend at all
  net_listener_t *probe = net_listener_init(net_proto_tcp, &loopback, NET_032_PORT,
                                            _accept_once, NULL);
  if (probe == NULL) {
    sys_printf("[net_032] no real net backend on this platform\n");
    return;
  }
  net_listener_deinit(probe);

  // Each listener, twice, so the first's socket and slot were released
  for (int i = 0; i < 2; i++) {
    _listener_once(net_proto_tcp, &loopback);
    _listener_once(net_proto_udp, &loopback);
  }
  sys_printf("[net_032] listeners deinitialized from their callbacks\n");

  // The connection, with the peer still connected, so the thread's mid-loop
  net_listener_t *listener =
      net_listener_init(net_proto_tcp, &loopback, NET_032_PORT, _accept_watch, NULL);
  test_assert(listener != NULL);
  for (int i = 0; i < 3; i++) {
    sys_iostream_t *client = _connect(net_proto_tcp, &loopback);
    test_assert(client != NULL);
    test_assert(sys_iostream_write(client, "ping", 4) == 4);
    char buf[4];
    test_assert(_read(client, buf, sizeof(buf)) == sizeof(buf));
    test_assert(memcmp(buf, "pong", 4) == 0);
    test_assert(_wait_done());
    sys_iostream_close(client);
  }
  net_listener_deinit(listener);
  sys_printf("[net_032] connections closed from their callbacks\n");
}

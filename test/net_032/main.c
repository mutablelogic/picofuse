#include <picofuse/net.h>
#include <picofuse/sys.h>
#include <test/test.h>

// Closing from a callback, on the thread which calls it (#117): a TCP listener
// and a UDP one which deinitialize themselves from their accept callback, and a
// connection which closes itself from its read callback while the peer's still
// connected. Each would wait on its own thread. Once each is done, the port can
// be listened on again, so the socket's closed; and the connection's closed when
// its close callback's called, as the peer sees its end then. Skips where
// there's no real net backend.

#define NET_032_PORT 17832
#define NET_032_WAIT_MS (5 * 1000)
#define NET_032_POLL_MS 20

static sys_atomic_t g_done;  // a callback's done what it's for
static sys_atomic_t g_ready; // a connection's read callback is set

// What a connection's read callback has had so far, as a TCP read may be in
// parts, and it doesn't wait for the rest, which its own thread brings. One
// connection at a time, so it's reset before each.
static char g_buf[4];
static size_t g_got;

// The peer of the connection which closes itself, and whether it had seen the
// connection's end when its close callback was called
static sys_iostream_t *g_client;
static sys_atomic_t g_peer_ended;

// Waits for a flag to be set, and clears it
static bool _wait(sys_atomic_t *flag) {
  uint64_t start = sys_timestamp_ms();
  while (sys_atomic_get(flag) == 0 && sys_timestamp_ms() - start < NET_032_WAIT_MS) {
    sys_sleep_ms(NET_032_POLL_MS);
  }
  bool set = sys_atomic_get(flag) != 0;
  sys_atomic_set(flag, 0);
  return set;
}

// A listener on the port, retried, as one deinitialized from its callback
// releases the port once that returns, a little after it's said it's done
static net_listener_t *_listen(net_proto_t proto, const net_addr_t *addr,
                               net_accept_callback_t callback) {
  net_listener_t *listener = NULL;
  uint64_t start = sys_timestamp_ms();
  while (listener == NULL && sys_timestamp_ms() - start < NET_032_WAIT_MS) {
    listener = net_listener_init(proto, addr, NET_032_PORT, callback, NULL);
    if (listener == NULL) {
      sys_sleep_ms(NET_032_POLL_MS);
    }
  }
  return listener;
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
  test_assert(_listen(proto, loopback, _accept_once) != NULL);
  sys_iostream_t *client = _connect(proto, loopback);
  test_assert(client != NULL);
  test_assert(sys_iostream_write(client, "ping", 4) == 4);
  test_assert(_wait(&g_done));
  sys_iostream_close(client);
}

///////////////////////////////////////////////////////////////////////////////
// A CONNECTION WHICH CLOSES ITSELF

// The connection's closed, so its peer sees its end, within a while
static void _on_close(void *user) {
  (void)user;
  uint64_t start = sys_timestamp_ms();
  while (!sys_iostream_eof(g_client) && sys_timestamp_ms() - start < 2000) {
    sys_sleep_ms(NET_032_POLL_MS);
  }
  sys_atomic_set(&g_peer_ended, sys_iostream_eof(g_client) ? 1 : 0);
}

static void _on_read(sys_iostream_t *conn, sys_iostream_mode_t event, void *userdata) {
  (void)event;
  (void)userdata;
  g_got += sys_iostream_read(conn, g_buf + g_got, sizeof(g_buf) - g_got);
  if (g_got == sizeof(g_buf) && memcmp(g_buf, "ping", 4) == 0) {
    sys_iostream_write(conn, "pong", 4);
    test_assert(sys_iostream_set_close_callback(conn, _on_close, NULL));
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
  sys_atomic_set(&g_ready, 1);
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
  net_listener_t *listener = _listen(net_proto_tcp, &loopback, _accept_watch);
  test_assert(listener != NULL);
  for (int i = 0; i < 3; i++) {
    g_got = 0;
    sys_iostream_t *client = _connect(net_proto_tcp, &loopback);
    test_assert(client != NULL);
    g_client = client;
    sys_atomic_set(&g_peer_ended, 0);
    test_assert(_wait(&g_ready)); // so the ping isn't before the callback
    test_assert(sys_iostream_write(client, "ping", 4) == 4);
    char buf[4];
    test_assert(_read(client, buf, sizeof(buf)) == sizeof(buf));
    test_assert(memcmp(buf, "pong", 4) == 0);
    test_assert(_wait(&g_done));
    test_assert(sys_atomic_get(&g_peer_ended) == 1);
    sys_iostream_close(client);
  }
  net_listener_deinit(listener);
  sys_printf("[net_032] connections closed from their callbacks\n");
}

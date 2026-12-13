#include <picofuse/hid.h>
#include <picofuse/net.h>
#include <picofuse/sys.h>
#include <string.h>
#include <test/test.h>

// hid_register_iostream() on a loopback TCP connection: what arrived before
// it's registered is an event on the first poll; however often more arrives
// between polls, that's one event; with no room in the queue, it's queued on
// a later poll, not lost; and deregistering leaves the stream open. Skips
// where there's no real net backend.

#define HID_018_PORT 17818
#define HID_018_WAIT_MS (5 * 1000)
#define HID_018_POLL_MS 10

static sys_iostream_t *g_server;
static sys_atomic_t g_accepted;

static void _accept(net_listener_t *listener, sys_iostream_t *conn,
                    const net_addr_t *remote, uint16_t remote_port, void *userdata) {
  (void)listener;
  (void)remote;
  (void)remote_port;
  (void)userdata;
  g_server = conn;
  sys_atomic_set(&g_accepted, 1);
}

// Waits a while for the RX thread to take what was sent
static void _settle(void) { sys_sleep_ms(100); }

// How many events a poll queues, all of which are the device's read events
static unsigned _poll(hid_t *hid, sys_event_queue_t *queue, hid_device_t *device) {
  hid_poll(hid);
  unsigned n = 0;
  hid_event_t *event;
  while ((event = (hid_event_t *)sys_event_queue_try_pop(queue)) != NULL) {
    test_assert(event->type == hid_event_type_iostream && event->device == device);
    test_assert((event->data.iostream.events & sys_iostream_event_read) != 0);
    hid_event_free(event);
    n++;
  }
  return n;
}

// Reads what's there
static size_t _drain(sys_iostream_t *stream) {
  char buf[64];
  size_t total = 0, n;
  while ((n = sys_iostream_read(stream, buf, sizeof(buf))) > 0) {
    total += n;
  }
  return total;
}

test_main_sys(0) {
  net_addr_t loopback = net_addr_v4(127, 0, 0, 1);
  net_listener_t *listener =
      net_listener_init(net_proto_tcp, &loopback, HID_018_PORT, _accept, NULL);
  if (listener == NULL) {
    sys_printf("[hid_018] no real net backend on this platform\n");
    return;
  }
  sys_iostream_t *client = net_open(net_proto_tcp, &loopback, HID_018_PORT, 0);
  test_assert(client != NULL);
  uint64_t start = sys_timestamp_ms();
  while (sys_atomic_get(&g_accepted) == 0 && sys_timestamp_ms() - start < HID_018_WAIT_MS) {
    sys_sleep_ms(HID_018_POLL_MS);
  }
  test_assert(sys_atomic_get(&g_accepted) != 0);

  // One event at most in the queue
  sys_event_queue_t *queue = sys_event_queue_init(1);
  hid_t *hid = hid_init(queue);
  test_assert(queue != NULL && hid != NULL);

  // Sent before it's registered, which the first poll's event is for
  test_assert(sys_iostream_write(client, "early", 5) == 5);
  _settle();
  hid_device_t *device = hid_register_iostream(hid, g_server, NULL);
  test_assert(device != NULL && hid_device_handle(device) == g_server);
  test_assert(_poll(hid, queue, device) == 1);
  test_assert(_drain(g_server) == 5);
  test_assert(_poll(hid, queue, device) == 0); // nothing since

  // Many arrivals between polls are one event
  for (int i = 0; i < 10; i++) {
    test_assert(sys_iostream_write(client, "x", 1) == 1);
    sys_sleep_ms(5);
  }
  _settle();
  test_assert(_poll(hid, queue, device) == 1);
  test_assert(_drain(g_server) == 10);

  // With the queue full, it waits for room rather than being lost
  test_assert(sys_iostream_write(client, "one", 3) == 3);
  _settle();
  hid_poll(hid); // queued, and not taken
  test_assert(_drain(g_server) == 3);
  test_assert(sys_iostream_write(client, "two", 3) == 3);
  _settle();
  hid_poll(hid); // no room
  test_assert(_poll(hid, queue, device) == 1); // the first
  test_assert(_poll(hid, queue, device) == 1); // and the second, kept
  test_assert(_drain(g_server) == 3);

  // Deregistering leaves it open: it's still the caller's
  test_assert(hid_deregister(hid, device));
  test_assert(sys_iostream_write(client, "end", 3) == 3);
  _settle();
  test_assert(_drain(g_server) == 3);

  sys_iostream_close(client);
  sys_iostream_close(g_server);
  net_listener_deinit(listener);
  hid_deinit(hid);
  sys_event_queue_deinit(queue);
  sys_printf("[hid_018] coalesced, kept while there's no room, and left open\n");
}

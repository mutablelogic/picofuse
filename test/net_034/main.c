#include <picofuse/hid.h>
#include <picofuse/hw.h>
#include <picofuse/net.h>
#include <picofuse/sys.h>
#include <string.h>
#include <test/test.h>

// A real connection without waiting, as net_register_hid()'s events: to
// 1.1.1.1's web server, which is asked for its headers, read as the stream's
// watched with hid_register_iostream(), until it closes; and one to an
// address which doesn't answer, which
// runs out of time. No hid_poll() waits. On a Pico it joins Wi-Fi first; it
// skips where there's no Wi-Fi to join, or elsewhere, no route to the server.
#define NET_034_WIFI_TIMEOUT_MS (30 * 1000)
#define NET_034_WAIT_MS (10 * 1000)
#define NET_034_POLL_MS 5
#define NET_034_SLOW_MS 50
#define NET_034_TIMEOUT_MS 1000
#define NET_034_CONNECT_MS 5000 // less than an event's waited for

static sys_event_queue_t *g_queue;
static hid_t *g_hid;
static uint64_t g_slowest;

#if defined(SYSTEM_NAME_PICO)
static hw_wifi_network_t g_network;
static volatile bool g_found = false, g_scanned = false;
static volatile hw_wifi_event_t g_joined = 0;

static void on_event(hw_wifi_t *wifi, hw_wifi_event_t event, const hw_wifi_network_t *network,
                     void *userdata) {
  (void)wifi;
  (void)userdata;
  if (event == hw_wifi_event_scan) {
    if (network == NULL) {
      g_scanned = true;
    } else if (strcmp(network->ssid, WIFI_SSID) == 0) {
      g_network = *network;
      g_found = true;
    }
  } else if (event != hw_wifi_event_joining && event != hw_wifi_event_status) {
    g_joined = event;
  }
}

static bool wait(volatile bool *flag, volatile hw_wifi_event_t *event) {
  uint64_t start = sys_timestamp_ms();
  while (!(flag != NULL ? *flag : *event != 0) &&
         sys_timestamp_ms() - start < NET_034_WIFI_TIMEOUT_MS) {
    hw_poll();
    sys_sleep_ms(100);
  }
  return flag != NULL ? *flag : *event != 0;
}

// Joined, or NULL to skip
static hw_wifi_t *join(void) {
  if (WIFI_SSID[0] == '\0') {
    sys_printf("[net_034] no WIFI_SSID environment variable set, skipping\n");
    return NULL;
  }
  hw_wifi_t *wifi = hw_wifi_init_client(NULL);
  if (wifi == NULL) {
    sys_printf("[net_034] no Wi-Fi on this board, skipping\n");
    return NULL;
  }
  hw_wifi_set_callback(wifi, on_event, NULL);
  test_assert(hw_wifi_scan(wifi) && wait(&g_scanned, NULL) && g_found);
  test_assert(hw_wifi_connect(wifi, &g_network, WIFI_PASSWORD));
  test_assert(wait(NULL, &g_joined) && g_joined == hw_wifi_event_connected);
  return wifi;
}
#endif

// The next event, polled for, or NULL in time
static hid_event_t *_next(void) {
  uint64_t start = sys_timestamp_ms();
  while (sys_timestamp_ms() - start < NET_034_WAIT_MS) {
    uint64_t before = sys_timestamp_ms();
    hid_poll(g_hid);
    uint64_t took = sys_timestamp_ms() - before;
    g_slowest = took > g_slowest ? took : g_slowest;
    hid_event_t *event = (hid_event_t *)sys_event_queue_try_pop(g_queue);
    if (event != NULL) {
      return event;
    }
    sys_sleep_ms(NET_034_POLL_MS);
  }
  return NULL;
}

// How the connection with an id ended: its stream, or NULL if it failed
static sys_iostream_t *_connected(uint32_t id) {
  hid_event_t *event = _next();
  net_connection_t connection;
  test_assert(event != NULL && net_event_connection(event, &connection));
  test_assert(connection.id == id);
  sys_iostream_t *stream = net_event_take_stream(event);
  hid_event_free(event);
  return stream;
}

test_main_hw(0) {
#if defined(SYSTEM_NAME_PICO)
  hw_wifi_t *wifi = join();
  if (wifi == NULL) {
    return;
  }
#endif
  g_queue = sys_event_queue_init(8);
  g_hid = hid_init(g_queue);
  test_assert(g_queue != NULL && g_hid != NULL);
  hid_device_t *device = net_register_hid(g_hid, NULL);
  test_assert(device != NULL);

  // The web server's headers, read as they arrive, until it closes. Within
  // the time an event's waited for; an address which can't be reached fails at
  // once.
  net_addr_t server = net_addr_v4(1, 1, 1, 1);
  uint32_t id = net_connect(net_proto_tcp, &server, 80, NET_034_CONNECT_MS);
  sys_iostream_t *stream = id != 0 ? _connected(id) : NULL;
  if (stream == NULL) {
#if defined(SYSTEM_NAME_PICO)
    test_assert(stream != NULL); // joined, so there's a route
#endif
    sys_printf("[net_034] no route to 1.1.1.1, skipping\n");
  } else {
    hid_device_t *watched = hid_register_iostream(g_hid, stream, NULL);
    test_assert(watched != NULL);
    const char *request = "HEAD / HTTP/1.0\r\nHost: one.one.one.one\r\n\r\n";
    test_assert(sys_iostream_write(stream, request, strlen(request)) == strlen(request));
    char head[8];
    size_t got = 0, total = 0;
    unsigned events = 0;
    for (;;) {
      // Whether it's ended is read first: once it has, all it sent is there
      bool ended = sys_iostream_eof(stream);
      char buf[64];
      size_t n;
      while ((n = sys_iostream_read(stream, buf, sizeof(buf))) > 0) {
        for (size_t i = 0; i < n && got < sizeof(head); i++) {
          head[got++] = buf[i];
        }
        total += n;
      }
      if (ended) {
        break;
      }
      hid_event_t *event = _next();
      test_assert(event != NULL);
      if (event->type == hid_event_type_iostream && event->device == watched) {
        events++;
      }
      hid_event_free(event);
    }
    sys_printf("[net_034] %u bytes of headers, in %u events\n", (unsigned)total, events);
    test_assert(got == sizeof(head) && memcmp(head, "HTTP/1.", 7) == 0);
    test_assert(hid_deregister(g_hid, watched));
    sys_iostream_close(stream);

    // An address which doesn't answer, so it runs out of time, though nothing
    // waits for it
    net_addr_t nowhere = net_addr_v4(10, 255, 255, 1);
    uint64_t start = sys_timestamp_ms();
    id = net_connect(net_proto_tcp, &nowhere, 80, NET_034_TIMEOUT_MS);
    test_assert(id != 0 && _connected(id) == NULL);
    uint64_t took = sys_timestamp_ms() - start;
    sys_printf("[net_034] no answer, failed in %u ms\n", (unsigned)took);
    test_assert(took < NET_034_TIMEOUT_MS + 1000);
  }

  sys_printf("[net_034] slowest hid_poll %u ms\n", (unsigned)g_slowest);
  test_assert(g_slowest < NET_034_SLOW_MS);
  hid_deregister(g_hid, device);
  hid_deinit(g_hid);
  sys_event_queue_deinit(g_queue);
#if defined(SYSTEM_NAME_PICO)
  hw_wifi_deinit(wifi);
#endif
}

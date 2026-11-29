#include <picofuse/hw.h>
#include <picofuse/net.h>
#include <picofuse/sys.h>
#include <test/test.h>

// hw_wifi_init_client()/hw_wifi_set_callback()/hw_wifi_deinit() lifecycle
// plus a real hw_wifi_scan(), on a Pico, or Linux with NetworkManager: a Mac
// has no Wi-Fi in picofuse, as macOS manages it. Where there's no backend, it
// says so and stops.
// NetworkManager waits up to 15 s for a scan, so there's room past that
#define HW_WIFI_TEST_SCAN_TIMEOUT_MS (25 * 1000)
#define HW_WIFI_TEST_POLL_MS 100

// Set by callbacks, which on Linux come from the backend's own thread
static sys_atomic_t g_scan_results;
static sys_atomic_t g_scan_done;
static sys_atomic_t g_scan_refused; // a second scan, from the first result, refused

static void on_event(hw_wifi_t *wifi, hw_wifi_event_t event,
                     const hw_wifi_network_t *network, void *userdata) {
  (void)userdata;
  if (event != hw_wifi_event_scan) {
    return;
  }
  if (network == NULL) {
    sys_atomic_set(&g_scan_done, 1);
    return;
  }
  // A second scan while this one is still reporting must be rejected
  if (sys_atomic_inc(&g_scan_results) == 1 && !hw_wifi_scan(wifi)) {
    sys_atomic_set(&g_scan_refused, 1);
  }
  sys_debugf("hw_016", "scan result: ssid=\"%s\" channel=%u rssi=%d auth=0x%02x",
             network->ssid, network->channel, network->rssi, network->auth);
}

test_main_hw(0) {
  net_addr_t addr;

  // NULL-safety: every operation must tolerate an invalid handle.
  test_assert(hw_wifi_scan(NULL) == false);
  test_assert(hw_wifi_connect(NULL, NULL, NULL) == false);
  test_assert(hw_wifi_disconnect(NULL) == false);
  test_assert(hw_wifi_get_address(NULL, net_addr_family_v4, &addr) == false);
  hw_wifi_deinit(NULL); // must not crash

  hw_wifi_t *wifi = hw_wifi_init_client(NULL);
  if (wifi == NULL) {
    sys_printf("[hw_016] no Wi-Fi client backend on this board\n");
    return;
  }

#if defined(SYSTEM_NAME_PICO)
  // Not associated yet - no address bound, for either family. On Linux, the
  // system may have joined a network already.
  test_assert(hw_wifi_get_address(wifi, net_addr_family_v4, &addr) == false);
  test_assert(hw_wifi_get_address(wifi, net_addr_family_v6, &addr) == false);
#endif

  // A freshly initialized handle has no callback attached - detaching
  // (NULL) and attaching are both safe to call at any time.
  hw_wifi_set_callback(wifi, NULL, NULL);
  hw_wifi_set_callback(wifi, on_event, NULL);

  // The handle is a singleton - a second init while this one is still
  // active must fail, whichever entry point is used.
  test_assert(hw_wifi_init_client(NULL) == NULL);
  test_assert(hw_wifi_init_accesspoint(NULL, "hw_016-test", "irrelevant",
                                       hw_wifi_auth_wpa2_aes) == NULL);

  sys_printf("[hw_016] scanning for nearby Wi-Fi networks...\n");
  sys_atomic_init(&g_scan_results, 0);
  sys_atomic_init(&g_scan_done, 0);
  sys_atomic_init(&g_scan_refused, 0);
  test_assert(hw_wifi_scan(wifi));

  uint64_t start = sys_timestamp_ms();
  while (!sys_atomic_get(&g_scan_done) &&
        sys_timestamp_ms() - start < HW_WIFI_TEST_SCAN_TIMEOUT_MS) {
    hw_poll();
    sys_sleep_ms(HW_WIFI_TEST_POLL_MS);
  }
  test_assert(sys_atomic_get(&g_scan_done));
  unsigned results = sys_atomic_get(&g_scan_results);
  sys_printf("[hw_016] scan complete: %u network(s) found\n", results);
  test_assert(results == 0 || sys_atomic_get(&g_scan_refused));

  hw_wifi_deinit(wifi);

  // The singleton is free again once deinited - a fresh init must succeed.
  hw_wifi_t *wifi2 = hw_wifi_init_client(NULL);
  test_assert(wifi2 != NULL);
  hw_wifi_deinit(wifi2);
}

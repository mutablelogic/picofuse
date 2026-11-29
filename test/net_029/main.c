#include <picofuse/hw.h>
#include <picofuse/net.h>
#include <picofuse/sys.h>
#include <string.h>
#include <test/test.h>

// A real lookup, through the system's servers: example.com's IPv4 address, then
// again from the cache, and a name which isn't there. On a Pico it joins Wi-Fi
// first, as DHCP gives it its servers. It skips where there's no Wi-Fi to join,
// no server, or no answer.
#define NET_029_WIFI_TIMEOUT_MS (30 * 1000)
#define NET_029_POLL_MS 100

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
         sys_timestamp_ms() - start < NET_029_WIFI_TIMEOUT_MS) {
    hw_poll();
    sys_sleep_ms(NET_029_POLL_MS);
  }
  return flag != NULL ? *flag : *event != 0;
}

// Joined, or NULL to skip
static hw_wifi_t *join(void) {
  if (WIFI_SSID[0] == '\0') {
    sys_printf("[net_029] no WIFI_SSID environment variable set, skipping\n");
    return NULL;
  }
  hw_wifi_t *wifi = hw_wifi_init_client(NULL);
  if (wifi == NULL) {
    sys_printf("[net_029] no Wi-Fi on this board, skipping\n");
    return NULL;
  }
  hw_wifi_set_callback(wifi, on_event, NULL);
  test_assert(hw_wifi_scan(wifi) && wait(&g_scanned, NULL) && g_found);
  test_assert(hw_wifi_connect(wifi, &g_network, WIFI_PASSWORD));
  test_assert(wait(NULL, &g_joined) && g_joined == hw_wifi_event_connected);
  return wifi;
}
#endif

test_main_hw(0) {
#if defined(SYSTEM_NAME_PICO)
  hw_wifi_t *wifi = join();
  if (wifi == NULL) {
    return;
  }
#endif
  net_dns_t *dns = net_dns_init(0);
  test_assert(dns != NULL);
  net_addr_t servers[NET_DNS_MAX_SERVERS];
  size_t n = net_dns_servers(dns, servers, NET_DNS_MAX_SERVERS);
  sys_printf("[net_029] %u server(s)\n", (unsigned)n);
  net_addr_t addr;
  if (n == 0 || !net_dns_resolve(dns, "example.com", net_addr_family_v4, &addr)) {
    sys_printf("[net_029] no server, or no answer - skipping\n");
  } else {
    char str[48];
    net_addr_to_string(&addr, str, sizeof(str));
    sys_printf("[net_029] example.com is %s\n", str);
    test_assert(addr.family == net_addr_family_v4);

    // Again, from the cache, at once
    uint32_t id = net_dns_lookup(dns, "EXAMPLE.COM", net_addr_family_v4);
    net_dns_result_t result;
    test_assert(net_dns_response(dns, id, &result) == net_dns_status_done);
    test_assert(memcmp(&result.addrs[0], &addr, sizeof(addr)) == 0);

    // A name which isn't there
    id = net_dns_lookup(dns, "picofuse-test.invalid", net_addr_family_v4);
    net_dns_status_t status;
    while ((status = net_dns_response(dns, id, &result)) == net_dns_status_pending) {
      sys_sleep_ms(10);
    }
    sys_printf("[net_029] picofuse-test.invalid: status %d\n", (int)status);
    test_assert(status == net_dns_status_notfound);
  }
  net_dns_deinit(dns);
#if defined(SYSTEM_NAME_PICO)
  hw_wifi_disconnect(wifi);
  hw_wifi_deinit(wifi);
#endif
}

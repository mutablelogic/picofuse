#include <picofuse/hid.h>
#include <picofuse/net.h>
#include <picofuse/sys.h>
#include <test/test.h>

// NTP by its server's name, looked up with the shared resolver as each request's
// sent, never waiting: a name which is an address, or localhost, where nothing
// answers, times out; one which isn't found fails; the resolver's own HID device
// doesn't report NTP's lookups; and time.cloudflare.com gives the time, where
// there's a network.
#define NET_030_TIMEOUT_MS 300
#define NET_030_POLL_MS 10
#define NET_030_SLOW_MS 50

// A request's end, checked without waiting, and the slowest check
static net_ntp_status_t finish(net_ntp_t *ntp, sys_date_t *date, uint64_t *slowest) {
  net_ntp_status_t status;
  do {
    sys_sleep_ms(NET_030_POLL_MS);
    uint64_t before = sys_timestamp_ms();
    status = net_ntp_response(ntp, date);
    uint64_t took = sys_timestamp_ms() - before;
    *slowest = took > *slowest ? took : *slowest;
  } while (status == net_ntp_status_pending);
  return status;
}

test_main_sys(0) {
  test_assert(net_ntp_init_host(NULL, 0, 0) == NULL);
  test_assert(net_ntp_init_host("", 0, 0) == NULL);

  // The longest name, with its final dot, and no longer
  char name[NET_DNS_MAX_NAME + 3];
  for (size_t i = 0; i < NET_DNS_MAX_NAME; i++) {
    name[i] = (i % 2 == 0) ? 'a' : '.';
  }
  name[NET_DNS_MAX_NAME] = '.';
  name[NET_DNS_MAX_NAME + 1] = '\0';
  net_ntp_t *longest = net_ntp_init_host(name, 0, 0);
  test_assert(longest != NULL);
  net_ntp_deinit(longest);
  name[NET_DNS_MAX_NAME] = 'a';
  test_assert(net_ntp_init_host(name, 0, 0) == NULL);

  // Where nothing answers, it times out, and no check waits
  uint64_t slowest = 0;
  sys_date_t date;
  net_ntp_t *ntp = net_ntp_init_host("localhost", 0, NET_030_TIMEOUT_MS);
  test_assert(ntp != NULL);
  test_assert(net_ntp_init_host("localhost", 0, 0) == NULL); // one at a time
  test_assert(net_ntp_request(ntp));
  test_assert(!net_ntp_request(ntp));
  test_assert(finish(ntp, &date, &slowest) == net_ntp_status_failed);
  test_assert(net_ntp_response(ntp, &date) == net_ntp_status_idle);
  test_assert(slowest < NET_030_SLOW_MS);
  net_ntp_deinit(ntp);

  // A name which isn't there fails
  ntp = net_ntp_init_host("picofuse-test.invalid", 0, NET_030_TIMEOUT_MS);
  test_assert(ntp != NULL);
  test_assert(net_ntp_request(ntp));
  test_assert(finish(ntp, &date, &slowest) == net_ntp_status_failed);
  net_ntp_deinit(ntp);

  // The resolver's HID device doesn't report NTP's own lookups
  net_dns_t *dns = net_dns_init(0);
  sys_event_queue_t *queue = sys_event_queue_init(4);
  hid_t *hid = hid_init(queue);
  test_assert(dns != NULL && queue != NULL && hid != NULL);
  hid_device_t *device = net_dns_register_hid(hid, dns, NULL);
  test_assert(device != NULL);
  ntp = net_ntp_init_host("127.0.0.1", 0, NET_030_TIMEOUT_MS);
  test_assert(ntp != NULL && net_ntp_request(ntp));
  hid_poll(hid);
  test_assert(sys_event_queue_try_pop(queue) == NULL);
  test_assert(finish(ntp, &date, &slowest) == net_ntp_status_failed);
  net_ntp_deinit(ntp);
  hid_deregister(hid, device);
  hid_deinit(hid);
  sys_event_queue_deinit(queue);
  net_dns_deinit(dns);
  sys_printf("[net_030] slowest check %u ms\n", (unsigned)slowest);

  // A real server, by its name
  ntp = net_ntp_init_host("time.cloudflare.com", 0, 3000);
  test_assert(ntp != NULL);
  if (net_ntp_read(ntp, &date)) {
    sys_printf("[net_030] time.cloudflare.com: seconds=%lld\n", (long long)date.seconds);
    test_assert(date.seconds > 1704067200);
  } else {
    sys_printf("[net_030] no reply from time.cloudflare.com - no network, skipping\n");
  }
  net_ntp_deinit(ntp);
}

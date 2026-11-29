#include <picofuse/hid.h>
#include <picofuse/net.h>
#include <picofuse/sys.h>
#include <test/test.h>

// The resolver, without a network: it's shared, until each init has a deinit; an
// address, or localhost, needs no query; a
// server set in place of the system's, which never answers (192.0.2.1,
// TEST-NET-1), times a lookup out without any call waiting; results come as HID
// events once there's a device; and a lookup's cancelled, and there are only so
// many at once. Where nothing can be sent at all, as on a Pico before a join, a
// lookup fails instead of timing out.
#define NET_028_TIMEOUT_MS 600
#define NET_028_POLL_MS 10
#define NET_028_SLOW_MS 50

static net_dns_status_t wait_for(net_dns_t *dns, uint32_t id, net_dns_result_t *result,
                                 uint64_t *slowest) {
  net_dns_status_t status;
  for (;;) {
    uint64_t before = sys_timestamp_ms();
    status = net_dns_response(dns, id, result);
    uint64_t took = sys_timestamp_ms() - before;
    *slowest = took > *slowest ? took : *slowest;
    if (status != net_dns_status_pending) {
      return status;
    }
    sys_sleep_ms(NET_028_POLL_MS);
  }
}

test_main_sys(0) {
  net_dns_t *dns = net_dns_init(0);
  test_assert(dns != NULL);
  test_assert(net_dns_init(0) == dns); // shared
  uint32_t before = net_dns_lookup(dns, "10.0.0.1", net_addr_family_v4);
  test_assert(before != 0);
  net_dns_deinit(dns); // still shared
  test_assert(net_dns_response(dns, before, NULL) == net_dns_status_done);
  net_dns_deinit(dns); // stopped
  test_assert(net_dns_lookup(dns, "10.0.0.1", net_addr_family_v4) == 0);
  dns = net_dns_init(NET_028_TIMEOUT_MS);
  test_assert(dns != NULL);
  uint32_t after = net_dns_lookup(dns, "10.0.0.1", net_addr_family_v4);
  test_assert(after > before); // ids carry on
  test_assert(net_dns_response(dns, after, NULL) == net_dns_status_done);
  test_assert(dns != NULL);
  test_assert(net_dns_lookup(NULL, "example.com", net_addr_family_v4) == 0);
  test_assert(net_dns_response(NULL, 1, NULL) == net_dns_status_idle);
  test_assert(!net_dns_event_result(NULL, NULL));

  // Names which won't do
  test_assert(net_dns_lookup(dns, NULL, net_addr_family_v4) == 0);
  test_assert(net_dns_lookup(dns, "", net_addr_family_v4) == 0);
  test_assert(net_dns_lookup(dns, "a..b", net_addr_family_v4) == 0);

  // NET_DNS_MAX_NAME, with or without a final dot, and no longer
  char name[NET_DNS_MAX_NAME + 3];
  for (size_t i = 0; i < NET_DNS_MAX_NAME; i++) {
    name[i] = (i % 2 == 0) ? 'a' : '.';
  }
  name[NET_DNS_MAX_NAME] = '.';
  name[NET_DNS_MAX_NAME + 1] = '\0';
  uint32_t longest = net_dns_lookup(dns, name, net_addr_family_v4);
  test_assert(longest != 0);
  net_dns_cancel(dns, longest);
  name[NET_DNS_MAX_NAME] = 'a';
  test_assert(net_dns_lookup(dns, name, net_addr_family_v4) == 0);

  // Addresses, and localhost, at once
  uint64_t slowest = 0;
  net_dns_result_t result;
  uint32_t id = net_dns_lookup(dns, "10.1.2.3", net_addr_family_v4);
  test_assert(id != 0);
  test_assert(net_dns_response(dns, id, &result) == net_dns_status_done);
  test_assert(result.id == id && result.count == 1 && result.addrs[0].addr.v4[1] == 1);
  test_assert(net_dns_response(dns, id, &result) == net_dns_status_idle); // once
  id = net_dns_lookup(dns, "::1", net_addr_family_v4);
  test_assert(net_dns_response(dns, id, &result) == net_dns_status_notfound);
  net_addr_t addr;
  test_assert(net_dns_resolve(dns, "LocalHost.", net_addr_family_v6, &addr));
  test_assert(addr.family == net_addr_family_v6 && addr.addr.v6[15] == 1);
  test_assert(net_dns_resolve(dns, "localhost", net_addr_family_v4, &addr));
  test_assert(addr.addr.v4[0] == 127 && addr.addr.v4[3] == 1);

  // A server set in place of the system's
  net_addr_t nowhere = net_addr_v4(192, 0, 2, 1);
  net_addr_t servers[NET_DNS_MAX_SERVERS];
  test_assert(!net_dns_set_server(dns, NET_DNS_MAX_SERVERS, &nowhere));
  test_assert(net_dns_set_server(dns, 0, &nowhere));
  test_assert(net_dns_servers(dns, servers, NET_DNS_MAX_SERVERS) == 1);
  test_assert(servers[0].addr.v4[0] == 192 && servers[0].addr.v4[3] == 1);

  // Times out, with no call waiting
  uint64_t start = sys_timestamp_ms();
  id = net_dns_lookup(dns, "example.com", net_addr_family_v4);
  test_assert(id != 0 && sys_timestamp_ms() - start < NET_028_SLOW_MS);
  net_dns_status_t status = wait_for(dns, id, &result, &slowest);
  uint64_t elapsed = sys_timestamp_ms() - start;
  sys_printf("[net_028] status %d after %u ms, slowest check %u ms\n", (int)status,
             (unsigned)elapsed, (unsigned)slowest);
  if (status == net_dns_status_failed) {
    sys_printf("[net_028] can't send a query - no network, skipping the rest\n");
    net_dns_deinit(dns);
    return;
  }
  test_assert(status == net_dns_status_timeout && result.count == 0);
  test_assert(elapsed >= NET_028_TIMEOUT_MS - NET_028_POLL_MS);
  test_assert(elapsed < NET_028_TIMEOUT_MS + NET_028_SLOW_MS); // its deadline
  test_assert(slowest < NET_028_SLOW_MS);

  // Only so many at once, and one cancelled is gone, and makes room
  uint32_t ids[NET_DNS_MAX_LOOKUPS];
  for (size_t i = 0; i < NET_DNS_MAX_LOOKUPS; i++) {
    ids[i] = net_dns_lookup(dns, "example.com", net_addr_family_v4);
    test_assert(ids[i] != 0);
  }
  test_assert(net_dns_lookup(dns, "example.org", net_addr_family_v4) == 0);
  net_dns_cancel(dns, ids[0]);
  test_assert(net_dns_response(dns, ids[0], NULL) == net_dns_status_idle);
  ids[0] = net_dns_lookup(dns, "example.org", net_addr_family_v4);
  test_assert(ids[0] != 0);
  for (size_t i = 0; i < NET_DNS_MAX_LOOKUPS; i++) {
    net_dns_cancel(dns, ids[i]);
  }

  // As HID events: an address at once, and a timeout later, and no poll waits
  sys_event_queue_t *queue = sys_event_queue_init(4);
  hid_t *hid = hid_init(queue);
  test_assert(queue != NULL && hid != NULL);
  hid_device_t *device = net_dns_register_hid(hid, dns, NULL);
  test_assert(device != NULL && hid_device_handle(device) == dns);
  test_assert(net_dns_register_hid(hid, dns, NULL) == NULL);
  uint32_t literal = net_dns_lookup(dns, "10.0.0.1", net_addr_family_v4);
  uint32_t timeout = net_dns_lookup(dns, "example.net", net_addr_family_v4);
  bool got_literal = false, got_timeout = false;
  slowest = 0;
  start = sys_timestamp_ms();
  while (!got_timeout && sys_timestamp_ms() - start < NET_028_TIMEOUT_MS * 3) {
    uint64_t before = sys_timestamp_ms();
    hid_poll(hid);
    uint64_t took = sys_timestamp_ms() - before;
    slowest = took > slowest ? took : slowest;
    hid_event_t *event = (hid_event_t *)sys_event_queue_try_pop(queue);
    if (event != NULL) {
      test_assert(net_dns_event_result(event, &result));
      if (result.id == literal) {
        test_assert(result.status == net_dns_status_done && result.addrs[0].addr.v4[3] == 1);
        got_literal = true;
      } else if (result.id == timeout) {
        test_assert(result.status == net_dns_status_timeout);
        got_timeout = true;
      }
      hid_event_free(event);
    }
    sys_sleep_ms(NET_028_POLL_MS);
  }
  sys_printf("[net_028] events: slowest hid_poll %u ms\n", (unsigned)slowest);
  test_assert(got_literal && got_timeout && slowest < NET_028_SLOW_MS);

  hid_deregister(hid, device);
  net_dns_deinit(dns);
  hid_deinit(hid);
  sys_event_queue_deinit(queue);
}

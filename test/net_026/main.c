#include <picofuse/hid.h>
#include <picofuse/net.h>
#include <picofuse/sys.h>
#include <test/test.h>

// NTP never waits: a request to a server which never replies (192.0.2.1,
// TEST-NET-1) is sent and checked without blocking, until it times out; and as a
// HID source, no hid_poll() takes anywhere near its timeout. Where a request
// can't be sent at all (no network yet, as on a Pico), it says so and stops.
#define NET_026_TIMEOUT_MS 500
#define NET_026_POLL_MS 10
#define NET_026_SLOW_MS 50

test_main_sys(0) {
  net_addr_t nowhere = net_addr_v4(192, 0, 2, 1);
  net_ntp_t *ntp = net_ntp_init(&nowhere, 0, NET_026_TIMEOUT_MS);
  test_assert(ntp != NULL);
  test_assert(net_ntp_request(NULL) == false);
  test_assert(net_ntp_response(NULL, NULL) == net_ntp_status_idle);
  test_assert(net_ntp_response(ntp, NULL) == net_ntp_status_idle);
  test_assert(!net_ntp_event_date(NULL, NULL));

  uint64_t start = sys_timestamp_ms();
  if (!net_ntp_request(ntp)) {
    sys_printf("[net_026] can't send a request - no network, skipping\n");
    net_ntp_deinit(ntp);
    return;
  }
  test_assert(sys_timestamp_ms() - start < NET_026_SLOW_MS);
  test_assert(net_ntp_request(ntp) == false); // one at a time

  // Pending, each check returning at once, until it times out
  sys_date_t date = {0};
  net_ntp_status_t status;
  uint64_t slowest = 0;
  while ((status = net_ntp_response(ntp, &date)) == net_ntp_status_pending) {
    test_assert(sys_timestamp_ms() - start < NET_026_TIMEOUT_MS * 4);
    sys_sleep_ms(NET_026_POLL_MS);
  }
  uint64_t elapsed = sys_timestamp_ms() - start;
  sys_printf("[net_026] failed after %u ms\n", (unsigned)elapsed);
  test_assert(status == net_ntp_status_failed);
  test_assert(elapsed >= NET_026_TIMEOUT_MS);
  test_assert(net_ntp_response(ntp, &date) == net_ntp_status_idle);
  sys_date_t untouched = {0};
  test_assert(net_ntp_read(ntp, &untouched) == false);

  // As a HID source, over two timeouts: no poll waits
  sys_event_queue_t *queue = sys_event_queue_init(4);
  test_assert(queue != NULL);
  hid_t *hid = hid_init(queue);
  test_assert(hid != NULL);
  hid_device_t *device = net_ntp_register_hid(hid, ntp, 0, NULL);
  test_assert(device != NULL);
  test_assert(hid_device_handle(device) == ntp);
  start = sys_timestamp_ms();
  while (sys_timestamp_ms() - start < NET_026_TIMEOUT_MS * 2) {
    uint64_t before = sys_timestamp_ms();
    hid_poll(hid);
    uint64_t took = sys_timestamp_ms() - before;
    slowest = took > slowest ? took : slowest;
    test_assert(sys_event_queue_try_pop(queue) == NULL);
    sys_sleep_ms(NET_026_POLL_MS);
  }
  sys_printf("[net_026] slowest hid_poll %u ms\n", (unsigned)slowest);
  test_assert(slowest < NET_026_SLOW_MS);

  hid_deregister(hid, device);
  net_ntp_deinit(ntp);
  hid_deinit(hid);
  sys_event_queue_deinit(queue);
}

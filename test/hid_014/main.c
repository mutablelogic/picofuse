#include <picofuse/hid.h>
#include <picofuse/sys.h>
#include <test/test.h>

// hid_event_current(): an event queued for a device which is deregistered, and
// whose slot's reused for another, isn't current, and the other's events are

static const hid_device_callbacks_t _none = {0};

test_main_hw(0) {
  sys_event_queue_t *queue = sys_event_queue_init(8);
  hid_t *hid = hid_init(queue);
  test_assert(queue != NULL && hid != NULL);
  test_assert(!hid_event_current(NULL));

  hid_device_t *first = hid_register(hid, "first", 1, hid_type_other, hid_class_unknown, 0,
                                     NULL, _none);
  test_assert(first != NULL);
  test_assert(hid_event_queue_keycode(first, hid_state_on, KEYCODE_A));

  // Deregistered, and its slot reused, while its event is queued
  test_assert(hid_deregister(hid, first));
  hid_device_t *second = hid_register(hid, "second", 2, hid_type_other, hid_class_unknown, 0,
                                      NULL, _none);
  test_assert(second == first); // the same slot
  test_assert(hid_event_queue_keycode(second, hid_state_on, KEYCODE_B));

  hid_event_t *old = (hid_event_t *)sys_event_queue_timed_pop(queue, 100);
  hid_event_t *now = (hid_event_t *)sys_event_queue_timed_pop(queue, 100);
  test_assert(old != NULL && now != NULL);
  test_assert(old->device == now->device);
  test_assert(old->data.keycode.keycode == KEYCODE_A && !hid_event_current(old));
  test_assert(now->data.keycode.keycode == KEYCODE_B && hid_event_current(now));
  hid_event_free(old);

  // Nor is it once it's deregistered
  test_assert(hid_deregister(hid, second));
  test_assert(!hid_event_current(now));
  hid_event_free(now);

  hid_deinit(hid);
  sys_event_queue_deinit(queue);
}

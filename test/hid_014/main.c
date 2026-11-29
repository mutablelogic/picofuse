#include <picofuse/hid.h>
#include <picofuse/sys.h>
#include <test/test.h>

// hid_event_current(): an event queued for a device which is deregistered, and
// whose slot's reused for another, isn't current, and the other's events are. And
// a repeating timer's event which outlives it doesn't release the one-shot timer
// which has its slot when it's freed: only the one-shot's own event does.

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

  // A repeating timer's event, kept while the timer's deregistered and a one-shot
  // timer takes its slot and fires
  hid_device_t *repeating = hid_register_timer(hid, 1, 20, true, NULL);
  test_assert(repeating != NULL);
  hid_event_t *stale = (hid_event_t *)sys_event_queue_timed_pop(queue, 1000);
  test_assert(stale != NULL && stale->type == hid_event_type_timer);
  test_assert(hid_deregister(hid, repeating));
  hid_event_t *extra;
  while ((extra = (hid_event_t *)sys_event_queue_try_pop(queue)) != NULL) {
    hid_event_free(extra); // any more it queued
  }
  hid_device_t *once = hid_register_timer(hid, 2, 20, false, NULL);
  test_assert(once == repeating); // the same slot
  hid_event_t *fired = (hid_event_t *)sys_event_queue_timed_pop(queue, 1000);
  test_assert(fired != NULL && fired->type == hid_event_type_timer);
  test_assert(!hid_event_current(stale) && hid_event_current(fired));

  // Freeing the stale event leaves the one-shot registered, and freeing its own
  // releases it
  hid_event_free(stale);
  test_assert(hid_device_info(once, NULL, NULL, NULL, NULL));
  hid_event_free(fired);
  test_assert(!hid_device_info(once, NULL, NULL, NULL, NULL));

  hid_deinit(hid);
  sys_event_queue_deinit(queue);
}

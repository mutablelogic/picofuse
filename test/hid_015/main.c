#include <picofuse/hid.h>
#include <picofuse/sys.h>
#include <test/test.h>

// A repeating timer's ticks while its last is still to be handled are skipped,
// not queued: a 2 ms timer left for 100 ms has one event waiting, not fifty, so
// the queue and the event pool have room for others. Once that one's freed, it
// ticks again.
test_main_sys(0) {
  sys_event_queue_t *queue = sys_event_queue_init(16);
  test_assert(queue != NULL);
  hid_t *instance = hid_init(queue);
  test_assert(instance != NULL);

  hid_device_t *timer = hid_register_timer(instance, 1, 2, true, NULL);
  test_assert(timer != NULL);
  sys_sleep_ms(100);

  // One waiting, and while it's held, nothing more, as freeing it lets the
  // next tick through
  hid_event_t *event = (hid_event_t *)sys_event_queue_try_pop(queue);
  test_assert(event != NULL && event->type == hid_event_type_timer && event->device == timer);
  test_assert(sys_event_queue_try_pop(queue) == NULL);
  sys_printf("[hid_015] one waiting after 100 ms\n");
  hid_event_free(event);

  // Freed, so it ticks again, and again only once while it waits
  event = (hid_event_t *)sys_event_queue_timed_pop(queue, 500);
  test_assert(event != NULL && event->device == timer);
  sys_sleep_ms(50);
  test_assert(sys_event_queue_try_pop(queue) == NULL);
  hid_event_free(event);
  event = (hid_event_t *)sys_event_queue_timed_pop(queue, 500);
  test_assert(event != NULL && event->device == timer);
  hid_event_free(event);

  test_assert(hid_deregister(instance, timer));
  while ((event = (hid_event_t *)sys_event_queue_try_pop(queue)) != NULL) {
    hid_event_free(event);
  }
  hid_deinit(instance);
  sys_event_queue_deinit(queue);
}

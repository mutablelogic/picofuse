#include <picofuse/hid.h>
#include <picofuse/sys.h>
#include <string.h>
#include <test/test.h>

// A backend outside the HID module, registered with hid_register(): its state in
// the device's context, zeroed and there from init, with its first pointer what
// hid_device_handle() returns; and custom events, a value copied in and data
// freed with the event, or at once when the event can't be queued.

#define KIND_VALUE 1
#define KIND_DATA 2

typedef struct {
  void *handle; // first, as hid_device_handle() returns it
  uint32_t reads;
} backend_t;

static int g_frees = 0;
static void *g_freed = NULL;

static void on_free(void *data) {
  g_frees++;
  g_freed = data;
}

static bool on_init(hid_device_t *device, void *userdata) {
  (void)userdata;
  backend_t *backend = hid_device_context(device);
  test_assert(backend != NULL && backend->handle == NULL && backend->reads == 0);
  backend->handle = (void *)0xBEEF;
  return true;
}

static bool on_read(hid_device_t *device, void *userdata) {
  (void)userdata;
  backend_t *backend = hid_device_context(device);
  backend->reads++;
  return false;
}

test_main_sys(0) {
  test_assert(hid_device_context(NULL) == NULL);
  test_assert(sizeof(backend_t) <= HID_DEVICE_CONTEXT_SIZE);

  sys_event_queue_t *queue = sys_event_queue_init(1);
  test_assert(queue != NULL);
  hid_t *instance = hid_init(queue);
  test_assert(instance != NULL);

  hid_device_callbacks_t callbacks = {.init = on_init, .read = on_read};
  hid_device_t *device = hid_register(instance, "backend", 7, hid_type_other,
                                      hid_class_unknown, 0, (void *)0x1234, callbacks);
  test_assert(device != NULL);
  test_assert(hid_device_handle(device) == (void *)0xBEEF);
  test_assert(hid_device_userdata(device) == (void *)0x1234);
  hid_poll(instance);
  test_assert(((backend_t *)hid_device_context(device))->reads == 1);

  // A value, copied in, with the device's userdata
  uint32_t value = 0xCAFE;
  test_assert(hid_event_queue_custom(device, KIND_VALUE, &value, sizeof(value), NULL, NULL));
  hid_event_t *event = (hid_event_t *)sys_event_queue_try_pop(queue);
  test_assert(event != NULL && event->type == hid_event_type_custom && event->device == device);
  test_assert(event->data.custom.kind == KIND_VALUE && event->data.custom.size == sizeof(value));
  test_assert(event->data.custom.userdata == (void *)0x1234);
  uint32_t copied = 0;
  memcpy(&copied, event->data.custom.value, sizeof(copied));
  test_assert(copied == 0xCAFE);
  test_assert(event->data.custom.data == NULL);
  hid_event_free(event);
  test_assert(g_frees == 0);

  // Data, freed with the event, not before
  static int payload = 0;
  test_assert(hid_event_queue_custom(device, KIND_DATA, NULL, 0, &payload, on_free));
  event = (hid_event_t *)sys_event_queue_try_pop(queue);
  test_assert(event != NULL && event->data.custom.data == &payload && g_frees == 0);
  hid_event_free(event);
  test_assert(g_frees == 1 && g_freed == &payload);

  // Data's freed at once when it can't be queued: the queue's full, the value's
  // too big, or there's no device
  test_assert(hid_event_queue_custom(device, KIND_VALUE, NULL, 0, NULL, NULL));
  test_assert(!hid_event_queue_custom(device, KIND_DATA, NULL, 0, &payload, on_free));
  test_assert(g_frees == 2);
  event = (hid_event_t *)sys_event_queue_try_pop(queue);
  test_assert(event != NULL);
  hid_event_free(event);
  uint8_t big[HID_EVENT_CUSTOM_SIZE + 1] = {0};
  test_assert(!hid_event_queue_custom(device, KIND_VALUE, big, sizeof(big), &payload, on_free));
  test_assert(g_frees == 3);
  test_assert(!hid_event_queue_custom(device, KIND_VALUE, NULL, 1, &payload, on_free));
  test_assert(g_frees == 4);
  test_assert(!hid_event_queue_custom(NULL, KIND_DATA, NULL, 0, &payload, on_free));
  test_assert(g_frees == 5);

  // A queued event's data outlives its device, until the event's freed
  test_assert(hid_event_queue_custom(device, KIND_DATA, NULL, 0, &payload, on_free));
  test_assert(hid_deregister(instance, device));
  test_assert(hid_device_context(device) == NULL);
  test_assert(g_frees == 5);
  event = (hid_event_t *)sys_event_queue_try_pop(queue);
  test_assert(event != NULL && !hid_event_current(event));
  hid_event_free(event);
  test_assert(g_frees == 6);

  // Data of an event still out is freed as HID's deinitialized
  device = hid_register(instance, "backend", 8, hid_type_other, hid_class_unknown, 0, NULL,
                        callbacks);
  test_assert(device != NULL);
  test_assert(hid_event_queue_custom(device, KIND_DATA, NULL, 0, &payload, on_free));
  test_assert(g_frees == 6);
  hid_deinit(instance);
  test_assert(g_frees == 7);
  sys_printf("[hid_016] custom events and context\n");

  sys_event_queue_deinit(queue);
}

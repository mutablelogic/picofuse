#include <picofuse/dev/pimoroni/inkypack.h>
#include <picofuse/hid.h>
#include <picofuse/pix.h>
#include <picofuse/sys.h>
#include <test/pix.h>
#include <test/test.h>

// dev_inkypack_init() on a Pimoroni Pico Inky Pack: three boxes along the
// bottom, under buttons A, B and C, each filled while it's the last one
// pressed, for half a minute, at the fast speed, with only the boxes which
// change refreshed, partially. Without a pack attached BUSY's pulled up, so
// the first refresh is done at once and it stops there. Pico-only.

#define RUN_MS 30000
#define BOX_W 60
#define BOX_H 40

static int _pressed = -1; // the last button pressed, 0 to 2

// The box under a button
static pix_point_t _box(pix_size_t size, int i) {
  return (pix_point_t){.x = (int16_t)(size.w * (2 * i + 1) / 6 - BOX_W / 2),
                       .y = (int16_t)(size.h - BOX_H - 8)};
}

static void _draw(pix_display_t *display, pix_bitmap_t *bitmap, void *userdata) {
  (void)display;
  (void)userdata;
  pix_size_t size = bitmap->size;
  pix_bitmap_fill_rect(bitmap, (pix_point_t){0}, size, PIX_COLOR_WHITE);
  for (int i = 0; i < 3; i++) {
    pix_point_t box = _box(size, i);
    int16_t x = box.x, y = box.y;
    pix_bitmap_fill_rect(bitmap, (pix_point_t){.x = x, .y = y},
                         (pix_size_t){.w = BOX_W, .h = BOX_H}, PIX_COLOR_BLACK);
    if (i != _pressed) {
      pix_bitmap_fill_rect(bitmap, (pix_point_t){.x = (int16_t)(x + 3), .y = (int16_t)(y + 3)},
                           (pix_size_t){.w = BOX_W - 6, .h = BOX_H - 6}, PIX_COLOR_WHITE);
    }
  }
}

test_main_hw(0) {
  test_assert(dev_inkypack_display(NULL) == NULL);
  test_assert(dev_inkypack_uc8151(NULL) == NULL);
  test_assert(!dev_inkypack_register_hid(NULL, NULL, NULL));

  sys_event_queue_t *queue = sys_event_queue_init(8);
  test_assert(queue != NULL);
  hid_t *hid = hid_init(queue);
  test_assert(hid != NULL);

  dev_uc8151_config_t config = {.speed = dev_uc8151_speed_fast, .partial = 8};
  dev_inkypack_t *inky = dev_inkypack_init(&config);
  test_assert(inky != NULL);
  test_assert(dev_inkypack_init(NULL) == NULL); // its pins are in use
  pix_display_t *display = dev_inkypack_display(inky);
  test_assert(display != NULL);
  pix_display_set_callback(display, _draw, NULL);
  int marker = 0;
  test_assert(dev_inkypack_register_hid(inky, hid, &marker));

  // Each button is a device of its own, with the caller's userdata
  int buttons = 0;
  for (hid_device_t *device = hid_device_next(NULL); device != NULL;
       device = hid_device_next(device)) {
    uint32_t id = 0;
    if (hid_device_info(device, NULL, &id, NULL, NULL) && id >= DEV_INKYPACK_BUTTON_A &&
        id <= DEV_INKYPACK_BUTTON_C && hid_device_userdata(device) == &marker) {
      buttons++;
    }
  }
  test_assert(buttons == 3);

  // The first refresh: a pack's busy for it, and one which isn't attached isn't
  test_assert(test_pix_poll());
  bool attached = dev_uc8151_busy(dev_inkypack_uc8151(inky));
  sys_printf("[dev_inkypack] %s\n", attached ? "press A, B or C" : "no Inky Pack attached");

  int presses = 0;
  uint64_t start = sys_timestamp_ms();
  while (attached && sys_timestamp_ms() - start < RUN_MS) {
    hid_poll(hid);
    test_pix_poll();
    sys_event_t event = sys_event_queue_timed_pop(queue, 10);
    if (event == NULL || !hid_event_owned(hid, event)) {
      continue;
    }
    hid_event_t *e = (hid_event_t *)event;
    if (e->type == hid_event_type_keycode && (e->data.keycode.state & hid_state_on) != 0) {
      uint16_t key = e->data.keycode.keycode;
      int i = key == KEYCODE_A ? 0 : key == KEYCODE_B ? 1 : key == KEYCODE_C ? 2 : -1;
      test_assert(i >= 0);
      sys_printf("[dev_inkypack] %c pressed\n", 'A' + i);
      presses++;
      pix_size_t panel = {.w = DEV_UC8151_WIDTH, .h = DEV_UC8151_HEIGHT};
      pix_size_t box = {.w = BOX_W, .h = BOX_H};
      if (_pressed >= 0) {
        pix_display_invalidate(display, _box(panel, _pressed), box);
      }
      pix_display_invalidate(display, _box(panel, i), box);
      _pressed = i;
    }
    hid_event_free(e);
  }
  sys_printf("[dev_inkypack] %d presses\n", presses);

  // Its buttons stay the HID instance's
  dev_inkypack_deinit(inky);
  hid_deinit(hid);
  sys_event_queue_deinit(queue);
}

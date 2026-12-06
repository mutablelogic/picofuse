#include <picofuse/dev/pimoroni/picodisplay.h>
#include <picofuse/hid.h>
#include <picofuse/hw.h>
#include <picofuse/pix.h>
#include <picofuse/sys.h>
#include <test/pix.h>
#include <test/test.h>

// dev_picodisplay_init() on a Pimoroni Pico Display Pack: the RGB LED red,
// green and blue in turn, the backlight dimmed and back, then the screen and
// LED a color for each button pressed - A red, B green, X blue and Y white -
// until all four are pressed, or for 4 seconds. With nothing attached it
// still runs. Pico-only.

// The 2.8" pack's test includes this one, with these
#ifndef PICODISPLAY_INIT
#define PICODISPLAY_INIT dev_picodisplay_init
#define PICODISPLAY_LANDSCAPE_W 240
#define PICODISPLAY_LANDSCAPE_H 135
#endif

#define RUN_MS 4000
#define STEP_MS 500

static pix_color_t _color = PIX_COLOR_BLACK;

static void _draw(pix_display_t *display, pix_bitmap_t *bitmap, void *userdata) {
  (void)display;
  (void)userdata;
  pix_bitmap_fill_rect(bitmap, (pix_point_t){0}, bitmap->size, _color);
}

static void _wait(uint32_t ms) {
  uint64_t start = sys_timestamp_ms();
  while (sys_timestamp_ms() - start < ms) {
    test_pix_poll();
    sys_sleep_ms(5);
  }
}

test_main_hw(0) {
  test_assert(PICODISPLAY_INIT(45) == NULL);
  test_assert(dev_picodisplay_display(NULL) == NULL);
  test_assert(dev_picodisplay_led(NULL) == NULL);
  test_assert(dev_picodisplay_backlight(NULL) == NULL);
  test_assert(!dev_picodisplay_register_hid(NULL, NULL, NULL));

  sys_event_queue_t *queue = sys_event_queue_init(8);
  test_assert(queue != NULL);
  hid_t *hid = hid_init(queue);
  test_assert(hid != NULL);

  dev_picodisplay_t *pack = PICODISPLAY_INIT(90);
  test_assert(pack != NULL);
  test_assert(PICODISPLAY_INIT(90) == NULL); // its pins are in use
  pix_display_t *display = dev_picodisplay_display(pack);
  test_assert(display != NULL);
  pix_size_t size;
  dev_st7789_size(dev_picodisplay_st7789(pack), &size);
  test_assert(size.w == PICODISPLAY_LANDSCAPE_W && size.h == PICODISPLAY_LANDSCAPE_H);
  pix_display_set_callback(display, _draw, NULL);
  _wait(STEP_MS);

  // The LED, which keeps its color through a change of brightness
  hw_led_t *led = dev_picodisplay_led(pack);
  test_assert(led != NULL);
  static const pix_color_t rgb[] = {PIX_COLOR_RED, PIX_COLOR_GREEN, PIX_COLOR_BLUE};
  for (int i = 0; i < 3; i++) {
    test_assert(hw_led_set_color(led, 0, rgb[i]));
    _wait(STEP_MS);
  }
  test_assert(hw_led_set_brightness(led, 0, 20.0f));
  _wait(STEP_MS);
  test_assert(hw_led_set(led, 0, false));

  // The backlight, dimmed and back
  hw_led_t *backlight = dev_picodisplay_backlight(pack);
  test_assert(backlight != NULL);
  for (int percent = 100; percent >= 10; percent -= 10) {
    test_assert(hw_led_set_brightness(backlight, 0, (float)percent));
    _wait(50);
  }
  test_assert(hw_led_set_brightness(backlight, 0, 100.0f));

  // The buttons
  test_assert(dev_picodisplay_register_hid(pack, hid, NULL));
  sys_printf("[dev_picodisplay] press A, B, X and Y\n");
  static const struct {
    uint16_t keycode;
    char name;
    pix_color_t color;
  } buttons[] = {{KEYCODE_A, 'A', PIX_COLOR_RED},
                 {KEYCODE_B, 'B', PIX_COLOR_GREEN},
                 {KEYCODE_X, 'X', PIX_COLOR_BLUE},
                 {KEYCODE_Y, 'Y', PIX_COLOR_WHITE}};
  unsigned pressed = 0;
  uint64_t start = sys_timestamp_ms();
  while (pressed != 0xFu && sys_timestamp_ms() - start < RUN_MS) {
    hid_poll(hid);
    test_pix_poll();
    sys_event_t event = sys_event_queue_timed_pop(queue, 10);
    if (event == NULL || !hid_event_owned(hid, event)) {
      continue;
    }
    hid_event_t *e = (hid_event_t *)event;
    if (e->type == hid_event_type_keycode && (e->data.keycode.state & hid_state_on) != 0) {
      int i = 0;
      while (i < 4 && buttons[i].keycode != e->data.keycode.keycode) {
        i++;
      }
      test_assert(i < 4);
      sys_printf("[dev_picodisplay] %c pressed\n", buttons[i].name);
      pressed |= 1u << i;
      _color = buttons[i].color;
      hw_led_set_color(led, 0, _color);
      pix_display_invalidate_all(display);
    }
    hid_event_free(e);
  }
  sys_printf("[dev_picodisplay] %s\n", pressed == 0xFu ? "all four pressed" : "not all pressed");
  _wait(STEP_MS);

  dev_picodisplay_deinit(pack);
  hid_deinit(hid);
  sys_event_queue_deinit(queue);
}

#include <picofuse/dev.h>
#include <picofuse/hid.h>
#include <picofuse/pix.h>
#include <picofuse/sys.h>

// Text with pix's Spleen 8x16 font: its whole character set, lines in colors,
// one blended at half transparency over a bar, and a counter, which redraws
// only its own area each second. In a window on a Mac or Linux, which closing
// quits, or on a Pimoroni Presto's screen.

#define MARGIN 16

static const pix_font_t *_font = &pix_font_spleen_8x16;
static int _seconds = 0;

// Where the counter is, and its area, which is redrawn each second
static pix_point_t _counter;
static pix_size_t _counter_size;

// Whether a line, at a top, is in the area which changed
static bool _in(pix_point_t origin, pix_size_t size, int top, int height) {
  return top < origin.y + size.h && top + height > origin.y;
}

// Only what's in the area which changed is drawn: all of it the first time, and
// the counter after. Drawing everything each time would look the same, but on a
// Presto, so many writes to its PSRAM framebuffer starve the screen's scanout,
// and the top of the screen flickers black.
static void _draw(pix_display_t *display, pix_bitmap_t *bitmap, void *userdata) {
  (void)userdata;

  pix_point_t origin;
  pix_size_t size;
  if (!pix_display_dirty(display, &origin, &size)) {
    return;
  }
  pix_bitmap_set_op(bitmap, PIX_SET);
  pix_bitmap_fill_rect(bitmap, origin, size, PIX_COLOR_RGB(0x20, 0x20, 0x28));

  // The counter
  char counter[32];
  sys_sprintf(counter, sizeof(counter), "Seconds: %d", _seconds);
  pix_bitmap_draw_text(bitmap, _font, _counter, counter, PIX_COLOR_RGB(0xFF, 0xD0, 0x40));
  if (!_in(origin, size, MARGIN, _counter.y - MARGIN)) {
    return; // only the counter's changed
  }

  int16_t line = _font->height;
  pix_point_t at = {.x = MARGIN, .y = MARGIN};
  pix_bitmap_draw_text(bitmap, _font, at, "picofuse: Spleen 8x16", PIX_COLOR_WHITE);

  // Every character it has, 32 to a line
  at.y += 2 * line;
  char chars[4 * 33] = {0};
  int n = 0;
  for (int c = 32; c < 127; c++) {
    chars[n++] = (char)c;
    if ((c - 31) % 32 == 0) {
      chars[n++] = '\n';
    }
  }
  pix_bitmap_draw_text(bitmap, _font, at, chars, PIX_COLOR_RGB(0xC0, 0xC0, 0xC0));

  // Colors, each word where the last ended
  at.y += 4 * line;
  pix_point_t pen = pix_bitmap_draw_text(bitmap, _font, at, "Red", PIX_COLOR_RED);
  pen = pix_bitmap_draw_text(bitmap, _font, pen, ", ", PIX_COLOR_WHITE);
  pen = pix_bitmap_draw_text(bitmap, _font, pen, "green", PIX_COLOR_GREEN);
  pen = pix_bitmap_draw_text(bitmap, _font, pen, " and ", PIX_COLOR_WHITE);
  pix_bitmap_draw_text(bitmap, _font, pen, "blue", PIX_COLOR_RGB(0x40, 0x80, 0xFF));

  // White at half transparency, blended over a bar
  at.y += 2 * line;
  const char *blended = "Blended over the bar";
  pix_size_t text = pix_font_measure(_font, blended);
  pix_bitmap_fill_rect(bitmap, (pix_point_t){.x = at.x - 4, .y = at.y - 2},
                       (pix_size_t){.w = (uint16_t)(text.w + 8), .h = (uint16_t)(text.h + 4)},
                       PIX_COLOR_RGB(0x00, 0x80, 0x40));
  pix_bitmap_set_op(bitmap, PIX_BLEND);
  pix_bitmap_draw_text(bitmap, _font, at, blended, PIX_COLOR_RGBA(0xFF, 0xFF, 0xFF, 0x80));
  pix_bitmap_set_op(bitmap, PIX_SET);
}

int main(int argc, char *argv[]) {
  sys_init(argc, argv, 0, sys_stdio_none);
  hw_init();

#if defined(TEXT_PRESTO)
  dev_presto_config_t config = {.size = dev_presto_size_480, .clock = dev_presto_clock_200mhz};
  dev_presto_t *presto = dev_presto_init(&config);
  pix_display_t *display = presto != NULL ? dev_presto_display(presto) : NULL;
#else
  sys_event_queue_t *queue = sys_event_queue_init(16);
  hid_t *hid = hid_init(queue);
  dev_sdl_register_hid(hid, NULL); // closing the window is a quit
  pix_display_t *display =
      dev_sdl_init("text", (pix_size_t){.w = 480, .h = 272}, PIX_FMT_XRGB8888, dev_sdl_centered);
#endif
  if (display == NULL) {
    sys_puts("text: no display\n");
    hw_exit();
    sys_exit();
    return 1;
  }

  // The counter's area: just wide enough for any count, so as little as possible
  // is redrawn
  pix_size_t screen = pix_display_size(display);
  _counter = (pix_point_t){.x = MARGIN, .y = (int16_t)(screen.h - MARGIN - _font->height)};
  _counter_size = pix_font_measure(_font, "Seconds: 00000");
  pix_display_set_callback(display, _draw, NULL);

  bool quit = false;
  uint64_t next = sys_timestamp_ms() + 1000;
  while (!quit) {
    pix_poll();
    if (sys_timestamp_ms() >= next) {
      _seconds++;
      next += 1000;
      pix_display_invalidate(display, _counter, _counter_size);
    }
#if !defined(TEXT_PRESTO)
    hid_poll(hid);
    sys_event_t event;
    while ((event = sys_event_queue_try_pop(queue)) != NULL) {
      hid_event_t *hid_event = (hid_event_t *)event;
      quit = quit || (hid_event->type == hid_event_type_signal &&
                      hid_event->data.signal.signal == sys_env_signal_quit);
      hid_event_free(hid_event);
    }
#endif
    sys_sleep_ms(10);
  }

#if defined(TEXT_PRESTO)
  dev_presto_deinit(presto);
#else
  pix_display_deinit(display);
  hid_deinit(hid);
  sys_event_queue_deinit(queue);
#endif
  hw_exit();
  sys_exit();
  return 0;
}

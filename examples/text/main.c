#include <picofuse/dev.h>
#include <picofuse/hid.h>
#include <picofuse/pix.h>
#include <picofuse/sys.h>

// Text with pix's Spleen 8x16 font: its whole character set, lines in colors,
// one blended at half transparency over a bar, a ticker, which scrolls, and a
// counter, which redraws only its own area each second. In a window on a Mac or
// Linux, which closing quits, or on a Pimoroni Presto's screen.

#define MARGIN 16
#define BACKGROUND PIX_COLOR_RGB(0x20, 0x20, 0x28)
#define TICKER_BACKGROUND PIX_COLOR_RGB(0x30, 0x30, 0x48)
#define TICKER_COLOR PIX_COLOR_RGB(0x80, 0xE0, 0xFF)
#define TICKER_STEP 2 // pixels it scrolls by
#define TICKER_MS 20  // and how often

// How wide the ticker is: across the window, but narrower on a Presto, where
// what's redrawn each frame is copied between its framebuffers in PSRAM, and
// too much of that flickers the top of the screen (#144): 160 does, 96 doesn't
#if defined(TEXT_PRESTO)
#define TICKER_WIDTH 96
#else
#define TICKER_WIDTH 0 // the screen's width, less margins
#endif

static const pix_font_t *_font = &pix_font_spleen_8x16;
static int _seconds = 0;
static int _seconds_drawn = -1;
static bool _drawn = false; // once everything has been

// The ticker's message, drawn once into a MONO bitmap, 8x16 a character, which
// the ticker's box scrolls through, from _offset, its column at the box's left
static const char _message[] = "Scrolled with pix_bitmap_blit, and drawn with "
                               "pix_bitmap_blit_mono from a bitmap of this "
                               "message  --  picofuse  --  ";
static uint8_t _message_data[16 * sizeof(_message)];
static pix_bitmap_t _message_bitmap;
static int _offset = 0;
static int _steps = 0; // scrolls due

// Where the ticker's box is, and its size
static pix_point_t _ticker;
static pix_size_t _ticker_size;

// Where the counter is, and its area, which is redrawn each second
static pix_point_t _counter;
static pix_size_t _counter_size;

// Whether a line, at a top, is in the area which changed
static bool _in(pix_point_t origin, pix_size_t size, int top, int height) {
  return top < origin.y + size.h && top + height > origin.y;
}

// The ticker's box from its column x, w wide: its background, and the message's
// columns there, from the MONO bitmap, in a color, wrapping at its end
static void _ticker_strip(pix_bitmap_t *bitmap, int x, int w) {
  pix_bitmap_fill_rect(bitmap, (pix_point_t){.x = (int16_t)(_ticker.x + x), .y = _ticker.y},
                       (pix_size_t){.w = (uint16_t)w, .h = _ticker_size.h}, TICKER_BACKGROUND);
  int width = _message_bitmap.size.w;
  int column = (_offset + x) % width;
  while (w > 0) {
    int n = w < width - column ? w : width - column;
    pix_bitmap_blit_mono(bitmap, (pix_point_t){.x = (int16_t)(_ticker.x + x), .y = _ticker.y},
                         &_message_bitmap, (pix_point_t){.x = (int16_t)column, .y = 0},
                         (pix_size_t){.w = (uint16_t)n, .h = _ticker_size.h}, TICKER_COLOR);
    x += n;
    w -= n;
    column = 0;
  }
}

// The ticker scrolled by n pixels: what's in its box blitted left, within the
// display, and only the strip that's new at the right drawn
static void _ticker_scroll(pix_bitmap_t *bitmap, int n) {
  int w = _ticker_size.w;
  n = n < w ? n : w;
  _offset = (_offset + n) % _message_bitmap.size.w;
  if (n < w) {
    pix_bitmap_blit(bitmap, _ticker, bitmap,
                    (pix_point_t){.x = (int16_t)(_ticker.x + n), .y = _ticker.y},
                    (pix_size_t){.w = (uint16_t)(w - n), .h = _ticker_size.h});
  }
  _ticker_strip(bitmap, w - n, n);
}

// The counter, over its own area
static void _draw_counter(pix_bitmap_t *bitmap) {
  char counter[32];
  sys_sprintf(counter, sizeof(counter), "Seconds: %d", _seconds);
  pix_bitmap_fill_rect(bitmap, _counter, _counter_size, BACKGROUND);
  pix_bitmap_draw_text(bitmap, _font, _counter, counter, PIX_COLOR_RGB(0xFF, 0xD0, 0x40));
  _seconds_drawn = _seconds;
}

// Everything: the text, the ticker's box, and the counter
static void _draw_all(pix_bitmap_t *bitmap) {
  pix_bitmap_fill_rect(bitmap, (pix_point_t){0}, bitmap->size, BACKGROUND);
  pix_bitmap_fill_rect(bitmap, (pix_point_t){.x = _ticker.x - 4, .y = _ticker.y - 3},
                       (pix_size_t){.w = (uint16_t)(_ticker_size.w + 8),
                                    .h = (uint16_t)(_ticker_size.h + 6)},
                       TICKER_BACKGROUND);
  _ticker_strip(bitmap, 0, _ticker_size.w);
  _draw_counter(bitmap);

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

// Only what changed is drawn: everything the first time, or when anything above
// the ticker is, and after that, the ticker's new strip and the counter.
// Drawing everything each time would look the same, but on a Presto, so many
// writes to its PSRAM framebuffer starve the screen's scanout, and the top of
// the screen flickers black.
static void _draw(pix_display_t *display, pix_bitmap_t *bitmap, void *userdata) {
  (void)userdata;

  pix_point_t origin;
  pix_size_t size;
  if (!pix_display_dirty(display, &origin, &size)) {
    return;
  }
  pix_bitmap_set_op(bitmap, PIX_SET);
  if (!_drawn || _in(origin, size, 0, _ticker.y - 3)) {
    _draw_all(bitmap);
    _drawn = true;
    _steps = 0;
    return;
  }
  if (_steps > 0) {
    _ticker_scroll(bitmap, _steps * TICKER_STEP);
    _steps = 0;
  }
  if (_seconds != _seconds_drawn) {
    _draw_counter(bitmap);
  }
}

int main(int argc, char *argv[]) {
  sys_init(argc, argv, 0, sys_stdio_none);
  hw_init();

  // The ticker's message, white bits in a MONO bitmap
  pix_size_t message = pix_font_measure(_font, _message);
  _message_bitmap = (pix_bitmap_t){.data = _message_data,
                                   .size = message,
                                   .stride = (message.w + 7) / 8,
                                   .fmt = PIX_FMT_MONO,
                                   .op = PIX_SET};
  if ((size_t)_message_bitmap.stride * message.h > sizeof(_message_data)) {
    sys_puts("text: the message doesn't fit its bitmap\n");
    hw_exit();
    sys_exit();
    return 1;
  }
  pix_bitmap_draw_text(&_message_bitmap, _font, (pix_point_t){0}, _message, PIX_COLOR_WHITE);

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

  // The ticker's box, above the counter
  _ticker_size = (pix_size_t){.w = (uint16_t)(TICKER_WIDTH > 0 ? TICKER_WIDTH : screen.w - 2 * MARGIN),
                              .h = _font->height};
  _ticker = (pix_point_t){.x = MARGIN, .y = (int16_t)(_counter.y - 2 * _font->height)};
  pix_display_set_callback(display, _draw, NULL);

  bool quit = false;
  uint64_t next = sys_timestamp_ms() + 1000;
  uint64_t tick = sys_timestamp_ms() + TICKER_MS;
  while (!quit) {
    pix_poll();
    uint64_t now = sys_timestamp_ms();
    if (now >= next) {
      _seconds++;
      next += 1000;
      pix_display_invalidate(display, _counter, _counter_size);
    }
    if (now >= tick) {
      int n = (int)((now - tick) / TICKER_MS) + 1;
      _steps += n;
      tick += (uint64_t)n * TICKER_MS;
      pix_display_invalidate(display, _ticker, _ticker_size);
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

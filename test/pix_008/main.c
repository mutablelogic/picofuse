#include "../../src/picofuse/pix/private.h"
#include <picofuse/pix.h>
#include <picofuse/sys.h>
#include <test/test.h>

// Draws posted without a poll: an invalidate posts at once when the backend's
// ready, and one which isn't is posted when its backend says it's ready, as
// from its interrupt, which asks it again, so a late one posts nothing; one
// which comes while a draw has it is kept until the draw's done; and a main
// worker's display is only posted by a poll there. With a backend of its own,
// in memory, so it runs anywhere.

#define WIDTH 8
#define HEIGHT 8

static uint32_t _pixels[WIDTH * HEIGHT];
static bool _ready = true;
static int _draws = 0;

static pix_bitmap_t *_lock(pix_display_t *display) {
  display->bitmap.data = _pixels;
  display->bitmap.stride = WIDTH * 4;
  return &display->bitmap;
}

static void _unlock(pix_display_t *display) { (void)display; }

static bool _poll(pix_display_t *display) {
  (void)display;
  return _ready;
}

// Once, while it's drawn: changed again, and its backend says it's ready, as
// its interrupt could, which it's then posted for once the draw lets it go
static bool _signal_in_draw = false;

static void _draw(pix_display_t *display, pix_bitmap_t *bitmap, void *userdata) {
  (void)bitmap;
  (void)userdata;
  _draws++;
  if (_signal_in_draw) {
    _signal_in_draw = false;
    pix_display_invalidate_all(display);
    _ready = true;
    _pix_display_ready(display);
  }
}

static const pix_display_ops_t _ops_any = {.lock = _lock, .unlock = _unlock, .poll = _poll};
static const pix_display_ops_t _ops_main = {
    .lock = _lock, .unlock = _unlock, .poll = _poll, .main = true};

static pix_display_t *_display(const pix_display_ops_t *ops) {
  pix_display_t *display =
      _pix_display_alloc(ops, (pix_size_t){.w = WIDTH, .h = HEIGHT}, PIX_FMT_RGBA32);
  test_assert(display != NULL);
  return display;
}

test_main_sys(0) {
  sys_event_queue_t *queue = sys_event_queue_init(4);
  test_assert(queue != NULL);

  // Before the display manager's started, nothing's posted
  pix_display_t *display = _display(&_ops_any);
  pix_display_set_callback(display, _draw, NULL);
  pix_display_invalidate_all(display);
  _pix_display_ready(display);
  test_assert(sys_event_queue_try_pop(queue) == NULL);
  pix_t *pix = pix_init(queue);
  test_assert(pix != NULL);

  // An invalidate posts it, without a poll, once
  pix_display_invalidate_all(display);
  pix_display_invalidate_all(display);
  sys_event_t event = sys_event_queue_try_pop(queue);
  test_assert(event == (sys_event_t)display && sys_event_queue_try_pop(queue) == NULL);
  test_assert(pix_draw(pix, event) && _draws == 1);

  // Not while the backend isn't ready, until it says it is; and a signal
  // which comes late, when it isn't ready again, posts nothing, as it's asked
  _ready = false;
  pix_display_invalidate_all(display);
  test_assert(sys_event_queue_try_pop(queue) == NULL);
  _pix_display_ready(display);
  test_assert(sys_event_queue_try_pop(queue) == NULL);
  _ready = true;
  _pix_display_ready(display);
  event = sys_event_queue_try_pop(queue);
  test_assert(event == (sys_event_t)display);
  test_assert(pix_draw(pix, event) && _draws == 2);

  // Ready with nothing changed posts nothing
  _pix_display_ready(display);
  test_assert(sys_event_queue_try_pop(queue) == NULL);

  // A signal while a poll or draw has it is kept, and it's posted once it's let
  // go: here, from its own draw, which isn't ready until the signal
  _ready = false;
  _signal_in_draw = true;
  pix_display_invalidate_all(display);
  test_assert(pix_poll(pix) == false);
  _ready = true;
  test_assert(pix_poll(pix));
  event = sys_event_queue_try_pop(queue);
  _ready = false;
  test_assert(pix_draw(pix, event) && _draws == 3);
  event = sys_event_queue_try_pop(queue);
  test_assert(event == (sys_event_t)display);
  test_assert(pix_draw(pix, event) && _draws == 4);
  _ready = true;
  pix_display_deinit(display);
  _pix_display_ready(NULL); // nothing

  // A main worker's display: posted only by a poll on the main worker, which
  // this is without a run loop, as its backend's poll is that thread's
  display = _display(&_ops_main);
  pix_display_set_callback(display, _draw, NULL);
  pix_display_invalidate_all(display);
  _pix_display_ready(display);
  test_assert(sys_event_queue_try_pop(queue) == NULL);
  test_assert(pix_poll(pix));
  event = sys_event_queue_try_pop(queue);
  test_assert(event == (sys_event_t)display);
  test_assert(pix_draw(pix, event) && _draws == 5);
  pix_display_deinit(display);

  pix_deinit(pix);
  sys_event_queue_deinit(queue);
}

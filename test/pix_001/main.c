#include "../../src/picofuse/pix/private.h"
#include <picofuse/pix.h>
#include <picofuse/sys.h>
#include <test/pix.h>
#include <test/test.h>

// test_pix_poll() only redraws a display which has changed, whose interval has
// passed, and whose backend is ready, and the draw callback gets the area
// which changed. With a backend of its own, in memory, so it runs anywhere.

#define WIDTH 64
#define HEIGHT 32

static bool _ready = true; // what the backend's poll reports
static bool _fail_lock = false; // whether the backend can't be locked
static int _locks = 0;
static int _draws = 0;
static pix_point_t _origin; // the area the last draw was given
static pix_size_t _size;
static pix_point_t _unlocked_origin; // the area its unlock was given
static pix_size_t _unlocked_size;
static bool _invalidate_while_drawing = false;
static uint32_t _pixels[WIDTH * HEIGHT];

static pix_bitmap_t *_lock(pix_display_t *display) {
  _locks++;
  if (_fail_lock) {
    return NULL;
  }
  display->bitmap.data = _pixels;
  display->bitmap.stride = WIDTH * 4;
  return &display->bitmap;
}

static void _unlock(pix_display_t *display) {
  _unlocked_origin = display->drawn_origin;
  _unlocked_size = display->drawn_size;
}

static bool _poll(pix_display_t *display) {
  (void)display;
  return _ready;
}

static const pix_display_ops_t _ops = {
    .lock = _lock, .unlock = _unlock, .poll = _poll, .deinit = NULL};

static void _draw(pix_display_t *display, pix_bitmap_t *bitmap, void *userdata) {
  (void)bitmap;
  test_assert(userdata == &_draws);
  _draws++;
  test_assert(pix_display_dirty(display, &_origin, &_size));
  if (_invalidate_while_drawing) {
    _invalidate_while_drawing = false;
    pix_display_invalidate(display, (pix_point_t){.x = 1, .y = 1},
                           (pix_size_t){.w = 1, .h = 1});
    // Still the area being drawn
    pix_point_t origin;
    test_assert(pix_display_dirty(display, &origin, NULL));
    test_assert(origin.x == _origin.x && origin.y == _origin.y);
  }
}

static bool _rect(pix_point_t origin, pix_size_t size, int x, int y, int w, int h) {
  return origin.x == x && origin.y == y && size.w == w && size.h == h;
}

test_main_sys(0) {
  // Invalid displays
  pix_display_set_interval(NULL, 10);
  pix_display_invalidate_all(NULL);
  pix_point_t origin;
  pix_size_t size;
  test_assert(!pix_display_dirty(NULL, &origin, &size));
  test_assert(_rect(origin, size, 0, 0, 0, 0));

  pix_display_t *display =
      _pix_display_alloc(&_ops, (pix_size_t){.w = WIDTH, .h = HEIGHT}, PIX_FMT_RGBA32);
  test_assert(display != NULL);
  test_assert(pix_display_size(display).w == WIDTH && pix_display_size(display).h == HEIGHT);
  test_assert(pix_display_size(NULL).w == 0 && pix_display_size(NULL).h == 0);

  // A new display has changed all over, but isn't drawn without a callback,
  // and stays changed
  test_assert(pix_display_dirty(display, &origin, &size));
  test_assert(_rect(origin, size, 0, 0, WIDTH, HEIGHT));
  test_assert(!test_pix_poll());
  test_assert(pix_display_dirty(display, NULL, NULL));

  // With one, it's drawn once, all over, and then not again until it changes
  pix_display_set_callback(display, _draw, &_draws);
  test_assert(test_pix_poll());
  test_assert(_draws == 1 && _rect(_origin, _size, 0, 0, WIDTH, HEIGHT));
  test_assert(_rect(_unlocked_origin, _unlocked_size, 0, 0, WIDTH, HEIGHT));
  test_assert(!pix_display_dirty(display, NULL, NULL));
  test_assert(!test_pix_poll() && !test_pix_poll());
  test_assert(_draws == 1 && _locks == 1);

  // An area, drawn as it is
  pix_display_invalidate(display, (pix_point_t){.x = 10, .y = 5},
                         (pix_size_t){.w = 4, .h = 3});
  test_assert(pix_display_dirty(display, &origin, &size));
  test_assert(_rect(origin, size, 10, 5, 4, 3));
  test_assert(test_pix_poll());
  test_assert(_draws == 2 && _rect(_origin, _size, 10, 5, 4, 3));
  test_assert(_rect(_unlocked_origin, _unlocked_size, 10, 5, 4, 3));

  // Two areas, combined into one which covers both
  pix_display_invalidate(display, (pix_point_t){.x = 2, .y = 20},
                         (pix_size_t){.w = 3, .h = 3});
  pix_display_invalidate(display, (pix_point_t){.x = 30, .y = 4},
                         (pix_size_t){.w = 2, .h = 2});
  test_assert(test_pix_poll());
  test_assert(_draws == 3 && _rect(_origin, _size, 2, 4, 30, 19));

  // Clipped to the display, and nothing if it's empty or outside it
  pix_display_invalidate(display, (pix_point_t){.x = -5, .y = HEIGHT - 2},
                         (pix_size_t){.w = 10, .h = 10});
  test_assert(pix_display_dirty(display, &origin, &size));
  test_assert(_rect(origin, size, 0, HEIGHT - 2, 5, 2));
  test_assert(test_pix_poll() && _draws == 4);
  pix_display_invalidate(display, (pix_point_t){.x = WIDTH, .y = 0},
                         (pix_size_t){.w = 10, .h = 10});
  pix_display_invalidate(display, (pix_point_t){.x = -20, .y = -20},
                         (pix_size_t){.w = 10, .h = 10});
  pix_display_invalidate(display, (pix_point_t){.x = 3, .y = 3},
                         (pix_size_t){.w = 0, .h = 10});
  test_assert(!pix_display_dirty(display, NULL, NULL));
  test_assert(!test_pix_poll() && _draws == 4);

  // The whole display
  pix_display_invalidate_all(display);
  test_assert(test_pix_poll() && _draws == 5 && _rect(_origin, _size, 0, 0, WIDTH, HEIGHT));

  // Not while the backend isn't ready, when it stays changed
  _ready = false;
  pix_display_invalidate_all(display);
  test_assert(!test_pix_poll() && _draws == 5);
  _ready = true;
  test_assert(test_pix_poll() && _draws == 6);

  // An area changed while it's drawn is posted once it's drawn, as the
  // backend's ready, and drawn straight after
  _invalidate_while_drawing = true;
  pix_display_invalidate_all(display);
  test_assert(test_pix_poll() && _draws == 8 && _rect(_origin, _size, 1, 1, 1, 1));
  test_assert(!pix_display_dirty(display, NULL, NULL));

  // At most once an interval, however often it changes: the interval's long
  // next to the sleep, as a busy machine can sleep for a lot longer than it's
  // asked to
  pix_display_set_interval(display, 1000);
  pix_display_invalidate_all(display);
  test_assert(!test_pix_poll()); // drawn just now
  sys_sleep_ms(100);
  test_assert(!test_pix_poll() && _draws == 8);
  sys_sleep_ms(950);
  test_assert(test_pix_poll() && _draws == 9);
  pix_display_invalidate_all(display);
  test_assert(!test_pix_poll() && _draws == 9);
  pix_display_set_interval(display, 0);
  test_assert(test_pix_poll() && _draws == 10);

  // No callback, so not drawn, and still changed
  pix_display_set_callback(display, NULL, NULL);
  pix_display_invalidate_all(display);
  test_assert(!test_pix_poll() && pix_display_dirty(display, NULL, NULL));

  pix_display_deinit(display);
  test_assert(!pix_display_dirty(display, NULL, NULL));

  // A first draw whose backend can't be locked isn't a draw: it's still
  // changed, and drawn next time, without waiting for its interval
  display =
      _pix_display_alloc(&_ops, (pix_size_t){.w = WIDTH, .h = HEIGHT}, PIX_FMT_RGBA32);
  test_assert(display != NULL);
  pix_display_set_callback(display, _draw, &_draws);
  pix_display_set_interval(display, 10000);
  int draws = _draws;
  _fail_lock = true;
  test_assert(!test_pix_poll() && _draws == draws);
  test_assert(pix_display_dirty(display, &origin, &size));
  test_assert(_rect(origin, size, 0, 0, WIDTH, HEIGHT));
  _fail_lock = false;
  test_assert(test_pix_poll() && _draws == draws + 1);
  test_assert(_rect(_origin, _size, 0, 0, WIDTH, HEIGHT));
  pix_display_invalidate_all(display);
  test_assert(!test_pix_poll()); // now it's drawn, its interval holds
  pix_display_deinit(display);
}

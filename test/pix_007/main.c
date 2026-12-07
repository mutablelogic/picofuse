#include "../../src/picofuse/pix/private.h"
#include <picofuse/pix.h>
#include <picofuse/sys.h>
#include <stdint.h>
#include <test/test.h>

// The display manager in a run loop on every core: pix_poll() on each worker
// posts a display's draw, and pix_draw() draws it on whichever worker takes
// it. A draw follows an invalidate, and invalidating while it draws draws it
// again after, one draw at a time; while worker 0 is held, another worker
// draws; a display whose backend is the main worker's is polled and drawn
// only there; and the interval is kept. With a backend of its own, in memory,
// so it runs anywhere.

#define WIDTH 16
#define HEIGHT 16
#define DRAWS 30        // each run's draws
#define HOLD_MS 100u    // how long worker 0's held at the start
#define INTERVAL_MS 20u // the interval's run
#define HOLD ((sys_event_t)(uintptr_t)1)

#if defined(SYSTEM_NAME_PICO)
#define _worker sys_thread_core() // a worker's pinned to its core
static void on_init(uint8_t worker_index) { test_assert(worker_index == sys_thread_core()); }
#else
static _Thread_local uint8_t _worker = UINT8_MAX;
static void on_init(uint8_t worker_index) { _worker = worker_index; }
#endif

static pix_t *_pix;
static uint32_t _pixels[WIDTH * HEIGHT];
static sys_atomic_t _draws;
static sys_atomic_t _drawing;   // draws at once
static sys_atomic_t _overlaps;  // times there were two
static sys_atomic_t _elsewhere; // draws off worker 0
static sys_atomic_t _polled_elsewhere; // the backend's polls off worker 0
static uint64_t _first_ms, _last_ms;   // the interval run's first and last draw

static pix_bitmap_t *_lock(pix_display_t *display) {
  display->bitmap.data = _pixels;
  display->bitmap.stride = WIDTH * 4;
  return &display->bitmap;
}

static void _unlock(pix_display_t *display) { (void)display; }

static bool _poll(pix_display_t *display) {
  (void)display;
  if (_worker != 0) {
    sys_atomic_inc(&_polled_elsewhere);
  }
  return true;
}

static const pix_display_ops_t _ops_any = {.lock = _lock, .unlock = _unlock, .poll = _poll};
static const pix_display_ops_t _ops_main = {
    .lock = _lock, .unlock = _unlock, .poll = _poll, .main = true};

// Invalidates itself while it draws, so another draw follows, until there have
// been DRAWS, when it stops
static void _draw(pix_display_t *display, pix_bitmap_t *bitmap, void *userdata) {
  (void)bitmap;
  (void)userdata;
  if (sys_atomic_inc(&_drawing) > 1u) {
    sys_atomic_inc(&_overlaps);
  }
  if (_worker != 0) {
    sys_atomic_inc(&_elsewhere);
  }
  uint32_t n = sys_atomic_inc(&_draws);
  uint64_t now = sys_timestamp_ms();
  if (n == 1u) {
    _first_ms = now;
  }
  _last_ms = now;
  sys_sleep_ms(2);
  if (n < DRAWS) {
    pix_display_invalidate_all(display);
  } else {
    sys_runloop_shutdown(0);
  }
  sys_atomic_dec(&_drawing);
}

static void on_poll(void) { pix_poll(_pix); }

static void on_event(sys_event_t event) {
  if (pix_event_owned(_pix, event)) {
    pix_draw(_pix, event);
  } else if (event == HOLD) {
    test_assert(_worker == 0);
    sys_sleep_ms(HOLD_MS);
  }
}

// A run with a display, held at the start or not, and with an interval or not:
// a queue and display manager of its own, as a run loop's shutdown shuts its
// queue down
static void _run(const pix_display_ops_t *ops, bool hold, uint32_t interval_ms) {
  sys_event_queue_t *queue = sys_event_queue_init(8);
  test_assert(queue != NULL);
  _pix = pix_init(queue);
  test_assert(_pix != NULL);
  sys_atomic_init(&_draws, 0);
  sys_atomic_init(&_drawing, 0);
  sys_atomic_init(&_overlaps, 0);
  sys_atomic_init(&_elsewhere, 0);
  sys_atomic_init(&_polled_elsewhere, 0);
  pix_display_t *display =
      _pix_display_alloc(ops, (pix_size_t){.w = WIDTH, .h = HEIGHT}, PIX_FMT_RGBA32);
  test_assert(display != NULL);
  pix_display_set_interval(display, interval_ms);
  pix_display_set_callback(display, _draw, NULL);
  if (hold) {
    test_assert(sys_event_queue_try_push_main(queue, HOLD));
  }
  test_assert(sys_runloop_run(0, queue, on_init, on_event, on_poll, NULL) == 0);
  pix_display_deinit(display);
  pix_deinit(_pix);
  sys_event_queue_deinit(queue);

  sys_printf("[pix_007] %s%s: %u draws, %u off worker 0, %u at once, %u polls off "
             "worker 0, %u ms\n",
             ops->main ? "main" : "any", interval_ms != 0 ? ", with an interval" : "",
             (unsigned)sys_atomic_get(&_draws), (unsigned)sys_atomic_get(&_elsewhere),
             (unsigned)sys_atomic_get(&_overlaps),
             (unsigned)sys_atomic_get(&_polled_elsewhere), (unsigned)(_last_ms - _first_ms));
  test_assert(sys_atomic_get(&_draws) == DRAWS);
  test_assert(sys_atomic_get(&_overlaps) == 0);
}

test_main_sys(0) {
  // Any worker draws it, and another while worker 0's held
  _run(&_ops_any, true, 0);
  if (sys_thread_numcores() > 1) {
    test_assert(sys_atomic_get(&_elsewhere) > 0);
  }

  // The main worker's: polled and drawn only there
  _run(&_ops_main, false, 0);
  test_assert(sys_atomic_get(&_elsewhere) == 0);
  test_assert(sys_atomic_get(&_polled_elsewhere) == 0);

  // At most once an interval, however often it's invalidated
  _run(&_ops_any, false, INTERVAL_MS);
  test_assert(_last_ms - _first_ms >= (uint64_t)(DRAWS - 1) * INTERVAL_MS);

  // There's one display manager; an event which isn't its own isn't drawn, nor
  // one for a display which is gone
  sys_event_queue_t *queue = sys_event_queue_init(8);
  test_assert(queue != NULL);
  test_assert(pix_init(NULL) == NULL);
  _pix = pix_init(queue);
  test_assert(_pix != NULL);
  test_assert(pix_init(queue) == NULL);
  test_assert(!pix_event_owned(_pix, HOLD) && !pix_draw(_pix, HOLD));
  pix_display_t *display =
      _pix_display_alloc(&_ops_any, (pix_size_t){.w = WIDTH, .h = HEIGHT}, PIX_FMT_RGBA32);
  test_assert(display != NULL);
  pix_display_set_callback(display, _draw, NULL);
  test_assert(pix_poll(_pix));
  sys_event_t event = sys_event_queue_try_pop(queue);
  test_assert(pix_event_owned(_pix, event));
  pix_display_deinit(display);
  test_assert(!pix_draw(_pix, event));

  // A display which takes a gone one's slot, while that one's event is still
  // queued, is drawn once, by whichever event comes first
  display = _pix_display_alloc(&_ops_any, (pix_size_t){.w = WIDTH, .h = HEIGHT}, PIX_FMT_RGBA32);
  test_assert(display != NULL);
  pix_display_set_callback(display, _draw, NULL);
  test_assert(pix_poll(_pix));
  event = sys_event_queue_try_pop(queue);
  pix_display_deinit(display);
  display = _pix_display_alloc(&_ops_any, (pix_size_t){.w = WIDTH, .h = HEIGHT}, PIX_FMT_RGBA32);
  test_assert(display != NULL && (sys_event_t)display == event);
  pix_display_set_callback(display, _draw, NULL);
  test_assert(pix_poll(_pix));
  sys_event_t fresh = sys_event_queue_try_pop(queue);
  sys_atomic_init(&_draws, DRAWS); // so it doesn't invalidate itself again
  test_assert(pix_draw(_pix, event));
  test_assert(!pix_draw(_pix, fresh));
  test_assert(sys_atomic_get(&_draws) == DRAWS + 1);
  pix_display_deinit(display);

  pix_deinit(_pix);
  test_assert(!pix_poll(_pix));
  sys_event_queue_deinit(queue);
}

#include "../../src/picofuse/hw/pico/dma.h"
#include <hardware/clocks.h>
#include <hardware/dma.h>
#include <hardware/structs/timer.h>
#include <picofuse/hw.h>
#include <picofuse/sys.h>
#include <pico/time.h>
#include <test/test.h>

// hw_dma_fifo_init_out(): a buffer's partitions sent round-robin to a FIFO,
// here a word of memory, paced by one of the DMA's own timers. Bad
// arguments are refused. Each partition's callback comes in turn, after it's
// been sent, and what it fills is what's sent next time round: the word
// counts up through every sample, none repeated or skipped. Samples go at
// the timer's rate, and returning false stops it. Picos only.

#define SAMPLES 64
#define PARTITIONS 4
#define RATE 48000   // samples a second
#define CALLBACKS 150 // about 200 ms

static uint32_t _buf[SAMPLES * PARTITIONS];
static volatile uint32_t _sink;

static struct {
  volatile uint32_t callbacks;
  volatile uint32_t next;     // the next sample's value, to fill with
  volatile bool out_of_turn;  // a partition other than the one expected
  volatile bool backwards;    // the word went down, seen from the callback
  volatile uint32_t first_us; // when the first callback came
  volatile uint32_t last_us;  // and the last
  volatile bool done;
} _out;

static bool _callback(void *buf, size_t samples, void *userdata) {
  (void)userdata;
  uint32_t n = _out.callbacks;
  uint32_t *expected = _buf + (n % PARTITIONS) * SAMPLES;
  if (buf != expected || samples != SAMPLES) {
    _out.out_of_turn = true;
  }
  uint32_t now = time_us_32();
  if (n == 0) {
    _out.first_us = now;
  }
  _out.last_us = now;

  // What's been sent so far is everything before this partition's next
  // turn: (n + 1) partitions, so the word's at most one partition on
  uint32_t sent = (n + 1) * SAMPLES;
  uint32_t sink = _sink;
  if (sink + 1 < sent || sink >= sent + SAMPLES) {
    _out.backwards = true;
  }

  uint32_t *fill = buf;
  for (size_t i = 0; i < samples; i++) {
    fill[i] = _out.next++;
  }
  _out.callbacks = n + 1;
  if (n + 1 == CALLBACKS) {
    _out.done = true;
    return false;
  }
  return true;
}

test_main_hw(0) {
  // Refused
  test_assert(hw_dma_fifo_init_out(&_sink, DREQ_FORCE, hw_dma_fifo_uint32, NULL, SAMPLES,
                                   PARTITIONS, _callback, NULL) == NULL);
  test_assert(hw_dma_fifo_init_out(&_sink, DREQ_FORCE, hw_dma_fifo_uint32, _buf, SAMPLES, 1,
                                   _callback, NULL) == NULL);
  test_assert(hw_dma_fifo_init_out(&_sink, DREQ_FORCE, hw_dma_fifo_uint32, _buf, 0,
                                   PARTITIONS, _callback, NULL) == NULL);
  test_assert(hw_dma_fifo_init_out(&_sink, DREQ_FORCE, hw_dma_fifo_uint32, _buf, SAMPLES,
                                   PARTITIONS, NULL, NULL) == NULL);

  // The timer pauses while a debugger halts the core, as the test runner's
  // does at the start, but DMA doesn't: so that they agree, it doesn't
  timer_hw->dbgpause = 0;

  // A DMA timer at RATE, as near as its fraction of the system clock gets
  int timer = dma_claim_unused_timer(false);
  test_assert(timer >= 0);
  uint32_t sys_hz = clock_get_hz(clk_sys);
  uint16_t den = (uint16_t)(sys_hz / RATE);
  dma_timer_set_fraction((uint)timer, 1, den);
  double rate = (double)sys_hz / den;

  // Every partition filled first, with the samples in order
  for (uint32_t i = 0; i < SAMPLES * PARTITIONS; i++) {
    _buf[i] = i;
  }
  _out.next = SAMPLES * PARTITIONS;
  hw_dma_fifo_t *dma =
      hw_dma_fifo_init_out(&_sink, dma_get_timer_dreq((uint)timer), hw_dma_fifo_uint32,
                           _buf, SAMPLES, PARTITIONS, _callback, NULL);
  test_assert(dma != NULL);
  hw_dma_fifo_start(dma);

  // Watched from here too, as it goes: the word only goes up
  uint32_t last = 0;
  uint64_t until = time_us_64() + 2000000;
  while (!_out.done && time_us_64() < until) {
    uint32_t sink = _sink;
    test_assert(sink >= last);
    last = sink;
  }
  test_assert(_out.done);
  sys_printf("callbacks=%u sink=%u span=%uus rate=%.0f\n", _out.callbacks, _sink,
             _out.last_us - _out.first_us, rate);
  test_assert(!_out.out_of_turn);
  test_assert(!_out.backwards);

  // It's stopped: the word doesn't move, and it's where the last partition
  // ended, as nothing was skipped
  uint32_t stopped = _sink;
  sleep_ms(10);
  test_assert(_sink == stopped);
  test_assert(stopped + 1 >= CALLBACKS * SAMPLES && stopped < (CALLBACKS + 1) * SAMPLES);

  // At the timer's rate, to within 1%, between the first callback and the last
  double measured =
      (double)(CALLBACKS - 1) * SAMPLES * 1e6 / (double)(_out.last_us - _out.first_us);
  test_assert(measured > rate * 0.99 && measured < rate * 1.01);

  // And it can be made again, its channels released
  dma = hw_dma_fifo_init_out(&_sink, dma_get_timer_dreq((uint)timer), hw_dma_fifo_uint32,
                             _buf, SAMPLES, PARTITIONS, _callback, NULL);
  test_assert(dma != NULL);
  hw_dma_fifo_deinit(dma);
  dma_timer_unclaim((uint)timer);
}

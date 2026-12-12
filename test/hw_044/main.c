#include "../../src/picofuse/hw/pico/dma.h"
#include <hardware/clocks.h>
#include <hardware/dma.h>
#include <hardware/pio.h>
#include <hardware/structs/timer.h>
#include <picofuse/hw.h>
#include <picofuse/sys.h>
#include <pico/time.h>
#include <test/test.h>

// hw_dma_fifo_init_out(): a buffer's partitions sent round-robin to a FIFO.
// Bad arguments are refused. Sent through a PIO state machine which moves
// each word from its TX FIFO to its RX FIFO, at a rate its clock sets, and
// captured from there with hw_dma_fifo_init_in(): every sample arrives, in
// order, none repeated or skipped; each partition's callback comes in turn,
// after it's been sent; samples go at the state machine's rate; and
// returning false stops it. Stopping releases its channels and its slot in
// the pool, again and again. Picos only.

#define SAMPLES 64
#define PARTITIONS 4
#define RATE 48000    // samples a second
#define CALLBACKS 150 // about 200 ms
#define RUNS (HW_DMA_FIFO_CAPACITY + 2)

static uint32_t _out_buf[SAMPLES * PARTITIONS];
static uint32_t _in_buf[SAMPLES * PARTITIONS];
static volatile uint32_t _sink;

// Sent: the partitions' callbacks
static struct {
  volatile uint32_t callbacks;
  volatile uint32_t next;     // the next sample's value, to fill with
  volatile bool out_of_turn;  // a partition other than the one expected
  volatile uint32_t first_us; // when the first callback came
  volatile uint32_t last_us;  // and the last
  volatile uint32_t stop;     // callbacks before it stops
  volatile bool done;
} _out;

// Received: every sample, checked against the one expected
static struct {
  volatile uint32_t samples;
  volatile uint32_t expected;
  volatile bool wrong;
  volatile uint32_t wrong_at, wrong_value;
} _in;

static bool _sent(void *buf, size_t samples, void *userdata) {
  (void)userdata;
  uint32_t n = _out.callbacks;
  if (buf != _out_buf + (n % PARTITIONS) * SAMPLES || samples != SAMPLES) {
    _out.out_of_turn = true;
  }
  uint32_t now = time_us_32();
  if (n == 0) {
    _out.first_us = now;
  }
  _out.last_us = now;

  uint32_t *fill = buf;
  for (size_t i = 0; i < samples; i++) {
    fill[i] = _out.next++;
  }
  _out.callbacks = n + 1;
  if (n + 1 == _out.stop) {
    _out.done = true;
    return false;
  }
  return true;
}

static bool _received(void *buf, size_t samples, void *userdata) {
  (void)userdata;
  const uint32_t *got = buf;
  for (size_t i = 0; i < samples; i++) {
    if (!_in.wrong && got[i] != _in.expected) {
      _in.wrong = true;
      _in.wrong_at = _in.expected;
      _in.wrong_value = got[i];
    }
    _in.expected++;
  }
  _in.samples += (uint32_t)samples;
  return true;
}

// Which DMA channels are claimed
static uint32_t _claimed(void) {
  uint32_t mask = 0;
  for (uint i = 0; i < NUM_DMA_CHANNELS; i++) {
    if (dma_channel_is_claimed(i)) {
      mask |= 1u << i;
    }
  }
  return mask;
}

// A state machine which moves each word from its TX FIFO to its RX FIFO,
// three cycles a word, at RATE words a second
static uint16_t _loop_code[3];
static pio_program_t _loop_program = {.instructions = _loop_code, .length = 3, .origin = -1};

static void _loop_start(PIO *pio, uint *sm, uint *offset) {
  _loop_code[0] = (uint16_t)pio_encode_pull(false, true);
  _loop_code[1] = (uint16_t)pio_encode_mov(pio_isr, pio_osr);
  _loop_code[2] = (uint16_t)pio_encode_push(false, true);
  test_assert(pio_claim_free_sm_and_add_program(&_loop_program, pio, sm, offset));
  pio_sm_config config = pio_get_default_sm_config();
  sm_config_set_wrap(&config, *offset, *offset + 2);
  sm_config_set_clkdiv(&config, (float)clock_get_hz(clk_sys) / (RATE * 3.0f));
  pio_sm_init(*pio, *sm, *offset, &config);
  pio_sm_set_enabled(*pio, *sm, true);
}

test_main_hw(0) {
  uint32_t claimed = _claimed();

  // Refused
  test_assert(hw_dma_fifo_init_out(&_sink, DREQ_FORCE, hw_dma_fifo_uint32, NULL, SAMPLES,
                                   PARTITIONS, _sent, NULL) == NULL);
  test_assert(hw_dma_fifo_init_out(&_sink, DREQ_FORCE, hw_dma_fifo_uint32, _out_buf, SAMPLES, 1,
                                   _sent, NULL) == NULL);
  test_assert(hw_dma_fifo_init_out(&_sink, DREQ_FORCE, hw_dma_fifo_uint32, _out_buf, 0,
                                   PARTITIONS, _sent, NULL) == NULL);
  test_assert(hw_dma_fifo_init_out(&_sink, DREQ_FORCE, hw_dma_fifo_uint32, _out_buf, SAMPLES,
                                   PARTITIONS, NULL, NULL) == NULL);
  test_assert(_claimed() == claimed);

  // The timer pauses while a debugger halts the core, as the test runner's
  // does at the start, but DMA doesn't: so that they agree, it doesn't
  timer_hw->dbgpause = 0;

  // Through the state machine: captured first, so nothing's missed, then
  // every partition filled with the samples in order, and sent
  PIO pio;
  uint sm, offset;
  _loop_start(&pio, &sm, &offset);
  hw_dma_fifo_t *in =
      hw_dma_fifo_init_in(&pio->rxf[sm], pio_get_dreq(pio, sm, false), hw_dma_fifo_uint32,
                          _in_buf, SAMPLES, PARTITIONS, _received, NULL);
  test_assert(in != NULL);
  hw_dma_fifo_start(in);
  for (uint32_t i = 0; i < SAMPLES * PARTITIONS; i++) {
    _out_buf[i] = i;
  }
  _out.next = SAMPLES * PARTITIONS;
  _out.stop = CALLBACKS;
  hw_dma_fifo_t *out =
      hw_dma_fifo_init_out(&pio->txf[sm], pio_get_dreq(pio, sm, true), hw_dma_fifo_uint32,
                           _out_buf, SAMPLES, PARTITIONS, _sent, NULL);
  test_assert(out != NULL);
  hw_dma_fifo_start(out);

  uint64_t until = time_us_64() + 2000000;
  while (!_out.done && time_us_64() < until) {
  }
  test_assert(_out.done);
  sleep_ms(10); // what's in the FIFOs, captured
  sys_printf("callbacks=%u received=%u span=%uus\n", _out.callbacks, _in.samples,
             _out.last_us - _out.first_us);
  if (_in.wrong) {
    sys_printf("sample %u received as %u\n", _in.wrong_at, _in.wrong_value);
  }
  test_assert(!_out.out_of_turn);
  test_assert(!_in.wrong);

  // Every partition's been received, and it's stopped
  uint32_t received = _in.samples;
  test_assert(received >= CALLBACKS * SAMPLES);
  sleep_ms(10);
  test_assert(_in.samples == received);

  // At the state machine's rate, to within 1%, between the first callback
  // and the last
  double measured =
      (double)(CALLBACKS - 1) * SAMPLES * 1e6 / (double)(_out.last_us - _out.first_us);
  test_assert(measured > RATE * 0.99 && measured < RATE * 1.01);

  // Its channels released when it stopped itself, and the capture's when
  // it's stopped
  hw_dma_fifo_deinit(in);
  pio_remove_program_and_unclaim_sm(&_loop_program, pio, sm, offset);
  test_assert(_claimed() == claimed);

  // Stopping itself, more times than there are slots: none's kept. Paced
  // by a DMA timer at RATE, as the interrupt has to come once a partition
  int timer = dma_claim_unused_timer(false);
  test_assert(timer >= 0);
  dma_timer_set_fraction((uint)timer, 1, (uint16_t)(clock_get_hz(clk_sys) / RATE));
  claimed = _claimed();
  for (int run = 0; run < RUNS; run++) {
    _out.callbacks = 0;
    _out.done = false;
    _out.stop = 2;
    out = hw_dma_fifo_init_out(&_sink, dma_get_timer_dreq((uint)timer), hw_dma_fifo_uint32,
                               _out_buf, SAMPLES, PARTITIONS, _sent, NULL);
    test_assert(out != NULL);
    hw_dma_fifo_start(out);
    until = time_us_64() + 100000;
    while (!_out.done && time_us_64() < until) {
    }
    test_assert(_out.done);
    test_assert(_claimed() == claimed);
  }

  // And stopped from outside, likewise
  for (int run = 0; run < RUNS; run++) {
    out = hw_dma_fifo_init_out(&_sink, DREQ_FORCE, hw_dma_fifo_uint32, _out_buf, SAMPLES,
                               PARTITIONS, _sent, NULL);
    test_assert(out != NULL);
    hw_dma_fifo_deinit(out);
    test_assert(_claimed() == claimed);
  }
  dma_timer_unclaim((uint)timer);
}

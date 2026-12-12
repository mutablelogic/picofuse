#include "dma.h"
#include "i2s.pio.h"
#include <hardware/clocks.h>
#include <hardware/pio.h>
#include <picofuse/hw.h>
#include <picofuse/sys.h>
#include <string.h>

// I2S out: a PIO state machine clocks 32-bit frames out, fed by a DMA ring
// (hw_dma_fifo_init_out()), whose partitions the callback fills again once
// they've been sent. Outputs come from a static pool; their rings from the
// heap, as their size is the caller's.

///////////////////////////////////////////////////////////////////////////////
// TYPES

struct hw_i2s_t {
  sys_atomic_t used;
  hw_gpio_t *data;
  hw_gpio_t *bclk;
  hw_gpio_t *lrclk;
  const pio_program_t *program; // i2s_out, or i2s_out_swapped
  PIO pio;
  uint sm;
  uint offset;
  hw_dma_fifo_t *dma;
  uint32_t *ring;
  uint32_t rate;
  hw_i2s_callback_t callback;
  void *userdata;
};

///////////////////////////////////////////////////////////////////////////////
// GLOBALS

static hw_i2s_t _hw_i2s_pool[HW_I2S_CAPACITY];

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

static hw_i2s_t *_hw_i2s_alloc(void) {
  for (size_t i = 0; i < HW_I2S_CAPACITY; i++) {
    uint32_t expected = 0;
    if (sys_atomic_compare_swap(&_hw_i2s_pool[i].used, &expected, 1)) {
      return &_hw_i2s_pool[i];
    }
  }
  return NULL;
}

static void _hw_i2s_free(hw_i2s_t *i2s) {
  sys_free(i2s->ring);
  i2s->ring = NULL;
  i2s->dma = NULL;
  i2s->callback = NULL;
  sys_atomic_set(&i2s->used, 0);
}

// A partition's been sent: the caller fills it again
static bool _hw_i2s_sent(void *buf, size_t samples, void *userdata) {
  hw_i2s_t *i2s = userdata;
  i2s->callback(i2s, buf, samples, i2s->userdata);
  return true;
}

// The divider for a rate, in 1/256ths: the program takes 64 cycles a frame
static uint32_t _hw_i2s_divider(uint32_t rate) {
  return (uint32_t)(((uint64_t)clock_get_hz(clk_sys) * 4u) / rate);
}

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

hw_i2s_t *hw_i2s_init_out(hw_gpio_t *data, hw_gpio_t *bclk, hw_gpio_t *lrclk,
                          const hw_i2s_config_t *config, hw_i2s_callback_t callback,
                          void *userdata) {
  if (data == NULL || bclk == NULL || lrclk == NULL || config == NULL ||
      callback == NULL || config->rate == 0) {
    return NULL;
  }
  size_t frames = config->frames != 0 ? config->frames : HW_I2S_DEFAULT_FRAMES;
  size_t partitions =
      config->partitions != 0 ? config->partitions : HW_I2S_DEFAULT_PARTITIONS;
  if (partitions < 2) {
    return NULL;
  }

  // The clocks are side-set from the lower of their pins, so they're next to
  // each other; the program's which of them is which
  uint8_t data_pin = hw_gpio_pin(data);
  uint8_t bclk_pin = hw_gpio_pin(bclk);
  uint8_t lrclk_pin = hw_gpio_pin(lrclk);
  const pio_program_t *program;
  uint entry_point;
  uint8_t base;
  if (lrclk_pin == bclk_pin + 1) {
    program = &i2s_out_program;
    entry_point = i2s_out_offset_entry_point;
    base = bclk_pin;
  } else if (bclk_pin == lrclk_pin + 1) {
    program = &i2s_out_swapped_program;
    entry_point = i2s_out_swapped_offset_entry_point;
    base = lrclk_pin;
  } else {
    return NULL;
  }
  if (data_pin == base || data_pin == base + 1) {
    return NULL;
  }

  // The divider's 16.8 bits: too slow a rate is refused
  uint32_t divider = _hw_i2s_divider(config->rate);
  if (divider < 256u || divider >= (1u << 24)) {
    return NULL;
  }

  hw_i2s_t *i2s = _hw_i2s_alloc();
  if (i2s == NULL) {
    return NULL;
  }
  i2s->ring = sys_calloc(frames * partitions, sizeof(uint32_t));
  if (i2s->ring == NULL) {
    _hw_i2s_free(i2s);
    return NULL;
  }
  i2s->callback = callback;
  i2s->userdata = userdata;

  // Everything's claimed before the pins are touched, so if something's not
  // there, they're left as they were
  uint8_t low = data_pin < base ? data_pin : base;
  uint8_t high = data_pin > base + 1 ? data_pin : base + 1;
  if (!pio_claim_free_sm_and_add_program_for_gpio_range(program, &i2s->pio, &i2s->sm,
                                                        &i2s->offset, low,
                                                        (uint)(high - low + 1), true)) {
    _hw_i2s_free(i2s);
    return NULL;
  }
  i2s->dma = hw_dma_fifo_init_out(&i2s->pio->txf[i2s->sm],
                                  pio_get_dreq(i2s->pio, i2s->sm, true), hw_dma_fifo_uint32,
                                  i2s->ring, frames, partitions, _hw_i2s_sent, i2s);
  if (i2s->dma == NULL) {
    pio_remove_program_and_unclaim_sm(program, i2s->pio, i2s->sm, i2s->offset);
    _hw_i2s_free(i2s);
    return NULL;
  }

  // The state machine, at the rate's divider, its pins low
  pio_sm_config sm_config = program == &i2s_out_program
                                ? i2s_out_program_get_default_config(i2s->offset)
                                : i2s_out_swapped_program_get_default_config(i2s->offset);
  sm_config_set_clkdiv_int_frac8(&sm_config, divider >> 8, (uint8_t)(divider & 0xFFu));
  i2s_out_program_init(i2s->pio, i2s->sm, i2s->offset, sm_config, entry_point, data_pin, base);
  i2s->program = program;
  i2s->data = data;
  i2s->bclk = bclk;
  i2s->lrclk = lrclk;
  i2s->rate = (uint32_t)(((uint64_t)clock_get_hz(clk_sys) * 4u) / divider);

  // Silence, until the callback fills a partition: the ring's zeroed, and
  // the DMA fills the state machine's FIFO before it starts
  hw_dma_fifo_start(i2s->dma);
  pio_sm_set_enabled(i2s->pio, i2s->sm, true);
  return i2s;
}

void hw_i2s_deinit(hw_i2s_t *i2s) {
  if (i2s == NULL || sys_atomic_get(&i2s->used) == 0 || i2s->dma == NULL) {
    return;
  }
  hw_dma_fifo_deinit(i2s->dma);
  pio_sm_set_enabled(i2s->pio, i2s->sm, false);
  pio_sm_clear_fifos(i2s->pio, i2s->sm);
  pio_remove_program_and_unclaim_sm(i2s->program, i2s->pio, i2s->sm, i2s->offset);
  hw_gpio_deinit(i2s->data);
  hw_gpio_deinit(i2s->bclk);
  hw_gpio_deinit(i2s->lrclk);
  i2s->data = i2s->bclk = i2s->lrclk = NULL;
  _hw_i2s_free(i2s);
}

///////////////////////////////////////////////////////////////////////////////
// PROPERTIES

uint32_t hw_i2s_rate(const hw_i2s_t *i2s) {
  return i2s != NULL ? i2s->rate : 0;
}

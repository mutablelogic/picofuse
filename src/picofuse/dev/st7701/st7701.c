#include "st7701.h"
#include <picofuse/hw.h>
#include <picofuse/sys.h>

#include <hardware/clocks.h>
#include <hardware/dma.h>
#include <hardware/irq.h>
#include <hardware/pio.h>
#include <hardware/structs/nvic.h>
#include <hardware/structs/xip.h>
#include <hardware/structs/xip_aux.h>
#include <hardware/xip_cache.h>
#include <pico/time.h>
#include <string.h>

#include "st7701_parallel.pio.h"
#include "st7701_timing.pio.h"

// An ST7701, after Pimoroni's driver for its Presto (github.com/pimoroni/presto,
// Copyright (c) 2024 Pimoroni Ltd, MIT licence, reproduced in full in LICENSE
// here), whose init sequence, timing and PIO programs these are.
//
// The timing state machine runs the sync pins and the dot clock from four words
// for each row: the front porch, HSYNC, the back porch and the display. They're
// the same each frame, so they're made once, and two DMA channels feed them to
// it in a loop, one sending the frame's words and chaining to the other, which
// starts it again. At the back porch of a row which is shown, it raises PIO IRQ
// 4, which starts the parallel state machine on its row. One DMA channel feeds
// it a row, and chains to a second, which reads the next row's address from a
// table of them, which ends with NULL, at which it stops, as writing NULL to a
// trigger doesn't start a channel. At the end of the frame, IRQ 1 starts the
// frame again. Nothing waits for an interrupt but that, of which there's a
// frame's blanking to spare, so the panel isn't upset by other interrupts, or
// another core, holding them up.
//
// At 480, each row is streamed from PSRAM into a ring of rows in SRAM, which the
// table points into, ST7701_LINES_AHEAD ahead of the row being sent, topped up
// at IRQ 0 at the end of each row's display, from how far the row table's been
// read, so an interrupt which is late, or which two have merged into, loses
// nothing.

///////////////////////////////////////////////////////////////////////////////
// CONSTANTS

#define ST7701_PANEL_HEIGHT ST7701_PANEL_SIZE
#define ST7701_DATA_PINS 18u // of which the 16 nearest d0 are used
#define ST7701_SYNC_PINS 4u  // HSYNC, VSYNC, DE and the dot clock
#define ST7701_PIO_MAX_HZ 34000000u
#define ST7701_LINES 32u       // the ring of row buffers, at 480, which a frame's are a multiple of
#define ST7701_LINES_AHEAD 30u // how far ahead of the row being sent they're filled, about 1.3 ms
_Static_assert(ST7701_LINES >= ST7701_LINES_AHEAD + 2u,
               "a row is filled where the one two before the next was, which is sent");
_Static_assert(ST7701_PANEL_HEIGHT % ST7701_LINES == 0, "a frame's rows fill the ring");
#define ST7701_TIMING_WORDS (ST7701_V_FRONT * 4u)
#define ST7701_PSRAM_MIN_DIV 8u // at 480, so the panel takes less than 60% of PSRAM
#define ST7701_IRQ_PRIORITY 0x40u

// Timing, in rows and dot clocks
#define ST7701_V_PULSE 8u
#define ST7701_V_BACK (5u + ST7701_V_PULSE)
#define ST7701_V_DISPLAY (ST7701_PANEL_HEIGHT + ST7701_V_BACK)
#define ST7701_V_FRONT (5u + ST7701_V_DISPLAY)
#define ST7701_H_FRONT 4u
#define ST7701_H_PULSE 16u
#define ST7701_H_BACK 30u
#define ST7701_H_DISPLAY 480u

// Timing words
#define ST7701_VSYNC_HIGH 0x80000000u
#define ST7701_HSYNC_HIGH 0x40000000u
#define ST7701_NOP 0xB042u
#define ST7701_IRQ_LINE 0xD000u     // IRQ 0, to the CPU: the ring's topped up, at 480
#define ST7701_IRQ_FRAME 0xD001u    // IRQ 1, to the CPU: the next frame
#define ST7701_IRQ_PARALLEL 0xD004u // IRQ 4, to the parallel state machine

// Commands: Command1
#define ST7701_SWRESET 0x01u
#define ST7701_SLPIN 0x10u
#define ST7701_SLPOUT 0x11u
#define ST7701_INVON 0x21u
#define ST7701_DISPOFF 0x28u
#define ST7701_DISPON 0x29u
#define ST7701_MADCTL 0x36u
#define ST7701_COLMOD 0x3Au
#define ST7701_CND2BKXSEL 0xFFu

// Command2 BK0
#define ST7701_PVGAMCTRL 0xB0u
#define ST7701_NVGAMCTRL 0xB1u
#define ST7701_LNESET 0xC0u
#define ST7701_PORCTRL 0xC1u
#define ST7701_INVSET 0xC2u
#define ST7701_RGBCTRL 0xC3u
#define ST7701_SDIR 0xC7u
#define ST7701_COLCTRL 0xCDu

// Command2 BK1
#define ST7701_VHRS 0xB0u
#define ST7701_VCOMS 0xB1u
#define ST7701_VGHSS 0xB2u
#define ST7701_TESTCMD 0xB3u
#define ST7701_VGLS 0xB5u
#define ST7701_PWCTRL1 0xB7u
#define ST7701_PWCTRL2 0xB8u
#define ST7701_PDR1 0xC1u
#define ST7701_PDR2 0xC2u

///////////////////////////////////////////////////////////////////////////////
// TYPES

struct _dev_st7701_t {
  hw_gpio_t *data[ST7701_DATA_PINS];
  hw_gpio_t *sync[ST7701_SYNC_PINS];
  hw_gpio_t *sck, *sda, *cs;

  PIO pio;
  int timing_sm, parallel_sm;
  int timing_offset, parallel_offset;
  int dma, dma_chain;       // a row to the parallel state machine, and the next's address
  int dma_timing, dma_loop; // a frame's timing words, and starting it again
  int dma_fill;             // at 480, copies rows from PSRAM into the ring
  bool irqs;
  uint core; // whose interrupts run it, which only it can disable

  uint16_t width, height;
  uint8_t row_shift; // rows are each sent 1 << row_shift times
  uint32_t div;      // the timing state machine's clock divider

  // At 240, the one framebuffer, in SRAM, and at 480, two in PSRAM, and the
  // ring of rows copied from them, in SRAM
  uint16_t *framebuffer[2];
  uint16_t *lines;

  // A frame's timing words, which the loop channel reads where to start them
  // again from, or NULL to stop; and each row's address, and then NULL
  uint32_t *timing;
  uint32_t *volatile timing_start;
  uint16_t **rows;

  // At 480: the framebuffer shown in this frame and the one chosen for the
  // next, one waiting to be shown, or -1, and the next row to fill, from this
  // frame's first, which is the next frame's from ST7701_PANEL_HEIGHT
  volatile uint8_t frame, next;
  volatile int8_t pending;
  uint32_t filled;

  // At 480, a user interrupt which the frame's raises once a swap has
  // happened, at a lower priority, to call `ready` from, or -1
  int ready_irq;
  void (*volatile ready)(void *arg);
  void *volatile ready_arg;
};

///////////////////////////////////////////////////////////////////////////////
// GLOBALS

// The one which is running, for the interrupts
static _dev_st7701_t *_dev_st7701 = NULL;

///////////////////////////////////////////////////////////////////////////////
// INTERRUPTS

// How many rows' addresses the chained channel has read, which is one past the
// row being sent
static inline uint32_t __not_in_flash_func(_dev_st7701_row)(_dev_st7701_t *st) {
  return (uint32_t)((dma_hw->ch[st->dma_chain].read_addr - (uintptr_t)st->rows) /
                    sizeof(uint16_t *));
}

// At 480, the ring topped up to ST7701_LINES_AHEAD past the row being sent, as
// many rows at once as are together in the framebuffer and the ring, and once
// the last fill's done, as the next interrupt tops up after it: streamed from
// PSRAM in its idle cycles into the XIP stream FIFO, which a channel empties
// into the ring, so no DMA read waits for PSRAM. The stream reads PSRAM itself,
// not the cache, so what's drawn is cleaned from the cache before it's shown -
// see _dev_st7701_swap(). The next frame's framebuffer is chosen at its first.
static void __not_in_flash_func(_dev_st7701_fill)(_dev_st7701_t *st) {
  uint channel = (uint)st->dma_fill;
  uint32_t target = _dev_st7701_row(st) + ST7701_LINES_AHEAD;
  if (st->filled >= target || dma_channel_is_busy(channel)) {
    return;
  }
  uint32_t row = st->filled;
  uint32_t frame_left = ST7701_PANEL_HEIGHT - row % ST7701_PANEL_HEIGHT;
  uint8_t fb = st->frame;
  if (row >= ST7701_PANEL_HEIGHT) {
    if (row == ST7701_PANEL_HEIGHT && st->pending >= 0) {
      st->next = (uint8_t)st->pending;
      st->pending = -1;
    }
    fb = st->next;
    row -= ST7701_PANEL_HEIGHT;
  }
  uint32_t count = target - st->filled;
  uint32_t ring_left = ST7701_LINES - row % ST7701_LINES;
  count = count < ring_left ? count : ring_left;
  count = count < frame_left ? count : frame_left;
  uint32_t words = count * st->width / 2u;
  dma_channel_set_trans_count(channel, words, false);
  dma_channel_set_write_addr(channel, st->lines + (row % ST7701_LINES) * st->width, true);
  xip_ctrl_hw->stream_addr = (uint32_t)(uintptr_t)(st->framebuffer[fb] + row * st->width);
  xip_ctrl_hw->stream_ctr = words;
  st->filled += count;
}

// The frame again: the parallel state machine restarted, at its start with an
// empty FIFO, and the first row queued, which it waits for IRQ 4 to send.
// pio_sm_restart() empties its shift registers without an instruction which
// could stall, keeping Y, and a jmp can't. At 480, its first rows were filled
// at the end of the last, from the framebuffer chosen then.
static void __not_in_flash_func(_dev_st7701_frame)(_dev_st7701_t *st) {
  uint sm = (uint)st->parallel_sm;
  dma_channel_set_read_addr((uint)st->dma_chain, &st->rows[ST7701_PANEL_HEIGHT], false);
  dma_channel_abort((uint)st->dma);
  pio_sm_set_enabled(st->pio, sm, false);
  pio_sm_clear_fifos(st->pio, sm);
  pio_sm_restart(st->pio, sm);
  pio_sm_exec(st->pio, sm, pio_encode_jmp((uint)st->parallel_offset));
  pio_sm_set_enabled(st->pio, sm, true);
  dma_channel_set_read_addr((uint)st->dma_chain, &st->rows[1], false);
  dma_channel_set_read_addr((uint)st->dma, st->rows[0], true);
  // If the fill fell behind, as while PSRAM's busy being drawn into, which the
  // stream waits for, this frame's filled from its first row, and some rows of
  // it may be an earlier frame's, rather than the fill stopping
  if (st->lines != NULL) {
    bool swapped = st->frame != st->next;
    st->frame = st->next;
    st->filled = st->filled > ST7701_PANEL_HEIGHT ? st->filled - ST7701_PANEL_HEIGHT : 0;
    // Raised here, as irq_set_pending() is in flash
    if (swapped && st->ready_irq >= 0) {
      nvic_hw->ispr[st->ready_irq / 32] = 1u << (st->ready_irq % 32);
    }
  }
}

// The user interrupt, once a swap has happened: what's waiting for it's told
static void _dev_st7701_ready_isr(void) {
  _dev_st7701_t *st = _dev_st7701;
  void (*ready)(void *arg) = st != NULL ? st->ready : NULL;
  if (ready != NULL) {
    ready(st->ready_arg);
  }
}

// IRQ 1, the end of the frame, and at 480, IRQ 0, the end of a row's display,
// either of which may be late, or two of which may have merged
static void __not_in_flash_func(_dev_st7701_isr)(void) {
  _dev_st7701_t *st = _dev_st7701;
  uint32_t irq = st->pio->irq;
  if (irq & 0x2u) {
    pio_interrupt_clear(st->pio, 1);
    _dev_st7701_frame(st);
  }
  if (irq & 0x1u) {
    pio_interrupt_clear(st->pio, 0);
  }
  if (st->lines != NULL) {
    _dev_st7701_fill(st);
  }
}

///////////////////////////////////////////////////////////////////////////////
// SERIAL BUS

// A 9-bit word, most significant bit first, sampled as the clock rises, which
// the bus allows at up to 15 MHz
static void _dev_st7701_word(_dev_st7701_t *st, uint16_t word) {
  for (int bit = 8; bit >= 0; bit--) {
    hw_gpio_set(st->sda, (word >> bit) & 1u);
    busy_wait_at_least_cycles(20);
    hw_gpio_set(st->sck, true);
    busy_wait_at_least_cycles(20);
    hw_gpio_set(st->sck, false);
  }
}

// A command, and its parameters, the ninth bit of which is 1 for data
static void _dev_st7701_command(_dev_st7701_t *st, uint8_t command, const char *data,
                                size_t len) {
  hw_gpio_set(st->cs, false);
  _dev_st7701_word(st, command);
  for (size_t i = 0; i < len; i++) {
    _dev_st7701_word(st, 0x100u | (uint8_t)data[i]);
  }
  hw_gpio_set(st->cs, true);
}

#define _ST7701_CMD(st, command, data) _dev_st7701_command(st, command, data, sizeof(data) - 1)

// Command2's banks, BK0, BK1 and BK3, or none
static void _dev_st7701_bank(_dev_st7701_t *st, int bank) {
  char select[] = {0x77, 0x01, 0x00, 0x00, 0x00};
  if (bank >= 0) {
    select[4] = (char)(0x10 | bank);
  }
  _dev_st7701_command(st, ST7701_CND2BKXSEL, select, sizeof(select));
}

// Pimoroni's sequence for the Presto's panel, much of which is specific to it,
// and some undocumented, but which it doesn't work without
static void _dev_st7701_setup(_dev_st7701_t *st, uint16_t rotation) {
  _dev_st7701_command(st, ST7701_SWRESET, NULL, 0);
  sleep_ms(150);

  _dev_st7701_bank(st, 0);
  _ST7701_CMD(st, ST7701_LNESET, "\x3b\x00");  // (59 + 1) * 8 = 480 lines
  _ST7701_CMD(st, ST7701_PORCTRL, "\x0d\x02"); // 13 back porch, 2 front porch
  _ST7701_CMD(st, ST7701_INVSET, "\x31\x01");
  _ST7701_CMD(st, ST7701_COLCTRL, "\x08"); // LED polarity reversed
  _ST7701_CMD(st, ST7701_PVGAMCTRL,
              "\x00\x11\x18\x0e\x11\x06\x07\x08\x07\x22\x04\x12\x0f\xaa\x31\x18");
  _ST7701_CMD(st, ST7701_NVGAMCTRL,
              "\x00\x11\x19\x0e\x12\x07\x08\x08\x08\x22\x04\x11\x11\xa9\x32\x18");
  // HV mode, data sampled on the dot clock's falling edge, half a dot clock from
  // where it changes: on the rising edge, at 480, pixels which changed many bits
  // were sometimes caught mid-change, as bright lines in gradients. Back porches.
  _ST7701_CMD(st, ST7701_RGBCTRL, "\x82\x2e\x0e");

  _dev_st7701_bank(st, 1);
  _ST7701_CMD(st, ST7701_VHRS, "\x60");    // 4.7375 V
  _ST7701_CMD(st, ST7701_VCOMS, "\x32");   // 0.725 V
  _ST7701_CMD(st, ST7701_VGHSS, "\x07");   // 15 V
  _ST7701_CMD(st, ST7701_TESTCMD, "\x80");
  _ST7701_CMD(st, ST7701_VGLS, "\x49");    // -10.17 V
  _ST7701_CMD(st, ST7701_PWCTRL1, "\x85"); // middle, min, min bias
  _ST7701_CMD(st, ST7701_PWCTRL2, "\x21"); // 6.6 V, -4.6 V
  _ST7701_CMD(st, ST7701_PDR1, "\x78");    // 1.6 us
  _ST7701_CMD(st, ST7701_PDR2, "\x78");    // 6.4 us

  // Undocumented, for the panel
  _ST7701_CMD(st, 0xE0, "\x00\x1b\x02");
  _ST7701_CMD(st, 0xE1, "\x08\xa0\x00\x00\x07\xa0\x00\x00\x00\x44\x44");
  _ST7701_CMD(st, 0xE2, "\x11\x11\x44\x44\xed\xa0\x00\x00\xec\xa0\x00\x00");
  _ST7701_CMD(st, 0xE3, "\x00\x00\x11\x11");
  _ST7701_CMD(st, 0xE4, "\x44\x44");
  _ST7701_CMD(st, 0xE5, "\x0a\xe9\xd8\xa0\x0c\xeb\xd8\xa0\x0e\xed\xd8\xa0\x10\xef\xd8\xa0");
  _ST7701_CMD(st, 0xE6, "\x00\x00\x11\x11");
  _ST7701_CMD(st, 0xE7, "\x44\x44");
  _ST7701_CMD(st, 0xE8, "\x09\xe8\xd8\xa0\x0b\xea\xd8\xa0\x0d\xec\xd8\xa0\x0f\xee\xd8\xa0");
  _ST7701_CMD(st, 0xEB, "\x02\x00\xe4\xe4\x88\x00\x40");
  _ST7701_CMD(st, 0xEC, "\x3c\x00");
  _ST7701_CMD(st, 0xED, "\xab\x89\x76\x54\x02\xff\xff\xff\xff\xff\xff\x20\x45\x67\x98\xba");
  _ST7701_CMD(st, ST7701_MADCTL, "\x00");
  _dev_st7701_bank(st, 3);
  _ST7701_CMD(st, 0xE5, "\xe4");

  _dev_st7701_bank(st, -1);
  _ST7701_CMD(st, ST7701_COLMOD, "\x66"); // 18 bits a pixel, of which 16 are wired

  // Rotated 180 degrees, mirrored down and across
  char madctl = rotation == 180 ? 0x10 : 0x00;
  char sdir = rotation == 180 ? 0x04 : 0x00;
  _dev_st7701_command(st, ST7701_MADCTL, &madctl, 1);
  _dev_st7701_bank(st, 0);
  _dev_st7701_command(st, ST7701_SDIR, &sdir, 1);
  _dev_st7701_bank(st, -1);

  _dev_st7701_command(st, ST7701_INVON, NULL, 0);
  sleep_ms(1);
  _dev_st7701_command(st, ST7701_SLPOUT, NULL, 0);
  sleep_ms(120);
  _dev_st7701_command(st, ST7701_DISPON, NULL, 0);
}

///////////////////////////////////////////////////////////////////////////////
// PIO

// A PIO block whose pins start at 0, with its first interrupt free, and room for
// both programs and two state machines
static bool _dev_st7701_claim_pio(_dev_st7701_t *st) {
  for (uint i = 0; i < NUM_PIOS; i++) {
    PIO pio = pio_get_instance(i);
    if (pio_get_gpio_base(pio) != 0 || irq_has_handler(PIO_IRQ_NUM(pio, 0))) {
      continue;
    }
    int timing_sm = pio_claim_unused_sm(pio, false);
    int parallel_sm = timing_sm < 0 ? -1 : pio_claim_unused_sm(pio, false);
    if (parallel_sm >= 0 && pio_can_add_program(pio, &st7701_timing_program)) {
      int timing_offset = pio_add_program(pio, &st7701_timing_program);
      if (pio_can_add_program(pio, &st7701_parallel_program)) {
        st->pio = pio;
        st->timing_sm = timing_sm;
        st->parallel_sm = parallel_sm;
        st->timing_offset = timing_offset;
        st->parallel_offset = pio_add_program(pio, &st7701_parallel_program);
        return true;
      }
      pio_remove_program(pio, &st7701_timing_program, (uint)timing_offset);
    }
    if (parallel_sm >= 0) {
      pio_sm_unclaim(pio, (uint)parallel_sm);
    }
    if (timing_sm >= 0) {
      pio_sm_unclaim(pio, (uint)timing_sm);
    }
  }
  return false;
}

// Both state machines, the timing one at the system clock over `div`, and the
// parallel one at the same clock, for a pixel each two dot clocks, or twice it
static void _dev_st7701_start_pio(_dev_st7701_t *st, uint8_t d0, uint8_t hsync) {
  PIO pio = st->pio;
  uint32_t div = st->div;

  for (uint i = 0; i < 16; i++) {
    pio_gpio_init(pio, d0 + i);
  }
  for (uint i = 0; i < ST7701_SYNC_PINS; i++) {
    pio_gpio_init(pio, hsync + i);
  }
  for (uint i = 16; i < ST7701_DATA_PINS; i++) {
    hw_gpio_set_mode(st->data[i], hw_gpio_output);
    hw_gpio_set(st->data[i], false);
  }

  uint sm = (uint)st->parallel_sm;
  pio_sm_set_consecutive_pindirs(pio, sm, d0, 16, true);
  pio_sm_set_consecutive_pindirs(pio, sm, hsync, ST7701_SYNC_PINS, true);
  pio_sm_config c = st7701_parallel_program_get_default_config((uint)st->parallel_offset);
  sm_config_set_out_pins(&c, d0, 16);
  sm_config_set_sideset_pins(&c, hsync + 2u); // DE
  sm_config_set_fifo_join(&c, PIO_FIFO_JOIN_TX);
  sm_config_set_out_shift(&c, true, false, 32);
  sm_config_set_in_shift(&c, true, false, 32);
  // At 480, at twice the timing state machine's clock, for a pixel a dot clock
  sm_config_set_clkdiv_int_frac8(&c, st->row_shift == 0 ? div / 2u : div, 0);
  pio_sm_init(pio, sm, (uint)st->parallel_offset, &c);
  pio_sm_put(pio, sm, (uint32_t)st->width / 2u - 1u);
  pio_sm_exec(pio, sm, pio_encode_pull(false, true));
  pio_sm_exec(pio, sm, pio_encode_mov(pio_y, pio_osr));

  // Which stalls with its FIFO empty until its DMA starts
  sm = (uint)st->timing_sm;
  c = st7701_timing_program_get_default_config((uint)st->timing_offset);
  sm_config_set_out_pins(&c, hsync, 2);
  sm_config_set_sideset_pins(&c, hsync + 3u); // the dot clock
  sm_config_set_fifo_join(&c, PIO_FIFO_JOIN_TX);
  sm_config_set_out_shift(&c, false, true, 32);
  sm_config_set_clkdiv_int_frac8(&c, div, 0);
  pio_sm_init(pio, sm, (uint)st->timing_offset, &c);

  // Both clocks from the same cycle, so a pixel always changes at the same
  // point in a dot clock
  uint32_t mask = (1u << st->timing_sm) | (1u << st->parallel_sm);
  pio_clkdiv_restart_sm_mask(pio, mask);
  pio_enable_sm_mask_in_sync(pio, mask);
}

// The channels: a row a transfer, two pixels at a time, chained to one which
// reads the next row's address; a frame's timing words, chained to one which
// starts them again; and at 480, one which fills the ring. The panel's are
// before the fill's, whose reads can wait, so their FIFOs never run dry.
static bool _dev_st7701_claim_dma(_dev_st7701_t *st) {
  int *channels[] = {&st->dma, &st->dma_chain, &st->dma_timing, &st->dma_loop, &st->dma_fill};
  size_t count = st->lines != NULL ? 5 : 4;
  for (size_t i = 0; i < count; i++) {
    *channels[i] = dma_claim_unused_channel(false);
    if (*channels[i] < 0) {
      return false;
    }
  }
  uint sm = (uint)st->parallel_sm;
  dma_channel_config c = dma_channel_get_default_config((uint)st->dma);
  channel_config_set_transfer_data_size(&c, DMA_SIZE_32);
  channel_config_set_dreq(&c, pio_get_dreq(st->pio, sm, true));
  channel_config_set_chain_to(&c, (uint)st->dma_chain);
  channel_config_set_high_priority(&c, true);
  dma_channel_configure((uint)st->dma, &c, &st->pio->txf[sm], NULL, st->width / 2u, false);

  c = dma_channel_get_default_config((uint)st->dma_chain);
  channel_config_set_transfer_data_size(&c, DMA_SIZE_32);
  channel_config_set_read_increment(&c, true);
  channel_config_set_high_priority(&c, true);
  dma_channel_configure((uint)st->dma_chain, &c, &dma_hw->ch[st->dma].al3_read_addr_trig,
                        &st->rows[ST7701_PANEL_HEIGHT], 1, false);

  sm = (uint)st->timing_sm;
  c = dma_channel_get_default_config((uint)st->dma_timing);
  channel_config_set_transfer_data_size(&c, DMA_SIZE_32);
  channel_config_set_dreq(&c, pio_get_dreq(st->pio, sm, true));
  channel_config_set_chain_to(&c, (uint)st->dma_loop);
  channel_config_set_high_priority(&c, true);
  dma_channel_configure((uint)st->dma_timing, &c, &st->pio->txf[sm], st->timing,
                        ST7701_TIMING_WORDS, false);

  c = dma_channel_get_default_config((uint)st->dma_loop);
  channel_config_set_transfer_data_size(&c, DMA_SIZE_32);
  channel_config_set_read_increment(&c, false);
  channel_config_set_high_priority(&c, true);
  dma_channel_configure((uint)st->dma_loop, &c, &dma_hw->ch[st->dma_timing].al3_read_addr_trig,
                        (const void *)&st->timing_start, 1, false);

  if (st->lines != NULL) {
    c = dma_channel_get_default_config((uint)st->dma_fill);
    channel_config_set_transfer_data_size(&c, DMA_SIZE_32);
    channel_config_set_read_increment(&c, false);
    channel_config_set_write_increment(&c, true);
    channel_config_set_dreq(&c, DREQ_XIP_STREAM);
    dma_channel_configure((uint)st->dma_fill, &c, st->lines, &xip_aux_hw->stream,
                          st->width / 2u, false);
  }
  return true;
}

// The frame's interrupt, and at 480, each row's, on this core, and then the
// timing words, which start the frame
static void _dev_st7701_start(_dev_st7701_t *st) {
  uint irq = PIO_IRQ_NUM(st->pio, 0);
  pio_set_irq0_source_enabled(st->pio, pis_interrupt1, true);
  if (st->lines != NULL) {
    pio_set_irq0_source_enabled(st->pio, pis_interrupt0, true);
  }
  irq_set_exclusive_handler(irq, _dev_st7701_isr);
  irq_set_priority(irq, ST7701_IRQ_PRIORITY);
  st->irqs = true;
  st->core = get_core_num();
  if (st->lines != NULL) {
    st->ready_irq = user_irq_claim_unused(false);
    if (st->ready_irq >= 0) {
      irq_set_exclusive_handler((uint)st->ready_irq, _dev_st7701_ready_isr);
      irq_set_enabled((uint)st->ready_irq, true);
    }
  }
  irq_set_enabled(irq, true);
  st->timing_start = st->timing;
  dma_channel_set_read_addr((uint)st->dma_timing, st->timing, true);
}

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

// The timing state machine's divider, the least which keeps its clock to
// ST7701_PIO_MAX_HZ, and at 480, even and at least ST7701_PSRAM_MIN_DIV. A
// frame is ST7701_FRAME_DOTS dot clocks, of two cycles each.
static void _dev_st7701_clock(_dev_st7701_t *st) {
  uint32_t sys_hz = clock_get_hz(clk_sys);
  uint32_t div = (sys_hz + ST7701_PIO_MAX_HZ - 1u) / ST7701_PIO_MAX_HZ;
  if (st->row_shift == 0) {
    div = div < ST7701_PSRAM_MIN_DIV ? ST7701_PSRAM_MIN_DIV : div + (div & 1u);
  }
  st->div = div;
}

// A frame's timing words, four a row, and IRQ 0 at the end of each row's
// display only at 480
static void _dev_st7701_timing(_dev_st7701_t *st) {
  uint32_t *word = st->timing;
  for (uint32_t row = 0; row < ST7701_V_FRONT; row++) {
    uint32_t vsync = row >= ST7701_V_PULSE ? ST7701_VSYNC_HIGH : 0;
    *word++ = vsync | ST7701_HSYNC_HIGH | ((ST7701_H_FRONT - 3u) << 16) | ST7701_NOP;
    *word++ = vsync | ((ST7701_H_PULSE - 3u) << 16) | ST7701_NOP;
    *word++ = vsync | ST7701_HSYNC_HIGH | ((ST7701_H_BACK - 3u) << 16) |
              ((row >= ST7701_V_BACK && row < ST7701_V_DISPLAY) ? ST7701_IRQ_PARALLEL
                                                                : ST7701_NOP);
    uint32_t end = ST7701_NOP;
    if (row == ST7701_V_DISPLAY) {
      end = ST7701_IRQ_FRAME;
    } else if (st->lines != NULL && row >= ST7701_V_BACK && row < ST7701_V_DISPLAY) {
      end = ST7701_IRQ_LINE;
    }
    *word++ = vsync | ST7701_HSYNC_HIGH | ((ST7701_H_DISPLAY - 3u) << 16) | end;
  }
}

// At 240, one framebuffer in SRAM; at 480, two in PSRAM and the ring of rows;
// and the timing words, and the rows' addresses, in SRAM
static bool _dev_st7701_alloc(_dev_st7701_t *st) {
  size_t pixels = (size_t)st->width * st->height;
  st->timing = sys_calloc(ST7701_TIMING_WORDS, sizeof(uint32_t));
  st->rows = sys_calloc(ST7701_PANEL_HEIGHT + 1u, sizeof(uint16_t *));
  if (st->timing == NULL || st->rows == NULL) {
    return false;
  }
  if (st->row_shift != 0) {
    st->framebuffer[0] = st->framebuffer[1] = sys_calloc(pixels, sizeof(uint16_t));
    if (st->framebuffer[0] == NULL) {
      return false;
    }
    for (uint32_t row = 0; row < ST7701_PANEL_HEIGHT; row++) {
      st->rows[row] = st->framebuffer[0] + (size_t)st->width * (row >> st->row_shift);
    }
    _dev_st7701_timing(st);
    return true;
  }
  sys_mem_arena_t *psram = sys_mem_psram();
  if (psram == NULL) {
    return false;
  }
  st->lines = sys_calloc((size_t)ST7701_LINES * st->width, sizeof(uint16_t));
  st->framebuffer[0] = sys_mem_arena_alloc(psram, pixels * sizeof(uint16_t));
  st->framebuffer[1] = sys_mem_arena_alloc(psram, pixels * sizeof(uint16_t));
  if (st->lines == NULL || st->framebuffer[0] == NULL || st->framebuffer[1] == NULL) {
    return false;
  }
  memset(st->framebuffer[0], 0, pixels * sizeof(uint16_t));
  memset(st->framebuffer[1], 0, pixels * sizeof(uint16_t));
  for (uint32_t row = 0; row < ST7701_PANEL_HEIGHT; row++) {
    st->rows[row] = st->lines + (row % ST7701_LINES) * st->width;
  }
  st->filled = ST7701_PANEL_HEIGHT; // the next frame's first
  _dev_st7701_timing(st);
  return true;
}

static void _dev_st7701_free(_dev_st7701_t *st) {
  if (st->irqs) {
    uint irq = PIO_IRQ_NUM(st->pio, 0);
    irq_set_enabled(irq, false);
    pio_set_irq0_source_enabled(st->pio, pis_interrupt0, false);
    pio_set_irq0_source_enabled(st->pio, pis_interrupt1, false);
    irq_remove_handler(irq, _dev_st7701_isr);
    pio_interrupt_clear(st->pio, 0);
    pio_interrupt_clear(st->pio, 1);
  }
  if (st->ready_irq >= 0) {
    irq_set_enabled((uint)st->ready_irq, false);
    irq_remove_handler((uint)st->ready_irq, _dev_st7701_ready_isr);
    user_irq_unclaim((uint)st->ready_irq);
    st->ready_irq = -1;
  }
  // Each pair's chain stops at NULL, and an abort can trigger the chain
  if (st->dma_timing >= 0) {
    st->timing_start = NULL;
    do {
      dma_channel_abort((uint)st->dma_timing);
    } while (dma_channel_is_busy((uint)st->dma_timing) ||
             (st->dma_loop >= 0 && dma_channel_is_busy((uint)st->dma_loop)));
  }
  if (st->dma >= 0 && st->dma_chain >= 0) {
    dma_channel_set_read_addr((uint)st->dma_chain, &st->rows[ST7701_PANEL_HEIGHT], false);
    do {
      dma_channel_abort((uint)st->dma);
    } while (dma_channel_is_busy((uint)st->dma) || dma_channel_is_busy((uint)st->dma_chain));
  }

  // Their interrupts, which they raise as they finish, though they're not
  // enabled, cleared, so the next to claim them doesn't see one at once
  if (st->dma_fill >= 0) {
    // The stream stopped, its channel too, and what it fetched emptied
    xip_ctrl_hw->stream_ctr = 0;
    dma_channel_abort((uint)st->dma_fill);
    while (!(xip_ctrl_hw->stat & XIP_STAT_FIFO_EMPTY_BITS)) {
      (void)xip_aux_hw->stream;
    }
  }
  int channels[] = {st->dma, st->dma_chain, st->dma_timing, st->dma_loop, st->dma_fill};
  for (size_t i = 0; i < sizeof(channels) / sizeof(channels[0]); i++) {
    int channel = channels[i];
    if (channel >= 0) {
      dma_hw->intr = 1u << channel;
      dma_channel_unclaim((uint)channel);
    }
  }
  if (st->pio != NULL) {
    uint sms[2] = {(uint)st->timing_sm, (uint)st->parallel_sm};
    for (int i = 0; i < 2; i++) {
      pio_sm_set_enabled(st->pio, sms[i], false);
      pio_sm_clear_fifos(st->pio, sms[i]);
      pio_sm_unclaim(st->pio, sms[i]);
    }
    pio_remove_program(st->pio, &st7701_timing_program, (uint)st->timing_offset);
    pio_remove_program(st->pio, &st7701_parallel_program, (uint)st->parallel_offset);
    pio_interrupt_clear(st->pio, 4);
  }
  for (uint i = 0; i < ST7701_DATA_PINS; i++) {
    hw_gpio_deinit(st->data[i]);
  }
  for (uint i = 0; i < ST7701_SYNC_PINS; i++) {
    hw_gpio_deinit(st->sync[i]);
  }
  hw_gpio_deinit(st->cs);
  hw_gpio_deinit(st->sda);
  hw_gpio_deinit(st->sck);
  // By its size, as any of them may not have been allocated
  if (st->row_shift == 0) {
    sys_free(st->lines);
    sys_mem_arena_free(sys_mem_psram(), st->framebuffer[1]);
    sys_mem_arena_free(sys_mem_psram(), st->framebuffer[0]);
  } else {
    sys_free(st->framebuffer[0]);
  }
  sys_free(st->rows);
  sys_free(st->timing);
  sys_free(st);
}

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

_dev_st7701_t *_dev_st7701_init(const _dev_st7701_config_t *config) {
  if (config == NULL || (config->size != 240 && config->size != ST7701_PANEL_SIZE) ||
      (config->rotation != 0 && config->rotation != 180)) {
    return NULL;
  }
  _dev_st7701_t *st = sys_calloc(1, sizeof(_dev_st7701_t));
  if (st == NULL) {
    return NULL;
  }
  st->dma = st->dma_chain = st->dma_timing = st->dma_loop = st->dma_fill = -1;
  st->ready_irq = -1;
  st->width = st->height = config->size;
  st->row_shift = config->size == ST7701_PANEL_SIZE ? 0 : 1;
  st->pending = -1;
  _dev_st7701_clock(st);

  // The pins, the serial bus's idle, with its chip select high
  bool ok = _dev_st7701 == NULL;
  for (uint i = 0; ok && i < ST7701_DATA_PINS; i++) {
    st->data[i] = hw_gpio_init(0, (uint8_t)(config->d0 + i), hw_gpio_none);
    ok = st->data[i] != NULL;
  }
  for (uint i = 0; ok && i < ST7701_SYNC_PINS; i++) {
    st->sync[i] = hw_gpio_init(0, (uint8_t)(config->hsync + i), hw_gpio_none);
    ok = st->sync[i] != NULL;
  }
  if (ok) {
    st->cs = hw_gpio_init(0, config->cs, hw_gpio_output);
    st->sck = hw_gpio_init(0, config->sck, hw_gpio_output);
    st->sda = hw_gpio_init(0, config->sda, hw_gpio_output);
    ok = st->cs != NULL && st->sck != NULL && st->sda != NULL;
  }
  if (ok) {
    hw_gpio_set(st->cs, true);
    hw_gpio_set(st->sck, false);
    ok = _dev_st7701_alloc(st) && _dev_st7701_claim_pio(st);
  }
  if (ok) {
    ok = _dev_st7701_claim_dma(st);
  }
  if (!ok) {
    _dev_st7701_free(st);
    return NULL;
  }

  // The state machines stall until the panel's set up, and then they're fed
  _dev_st7701_start_pio(st, config->d0, config->hsync);
  _dev_st7701_setup(st, config->rotation);
  _dev_st7701 = st;
  _dev_st7701_start(st);
  return st;
}

void _dev_st7701_deinit(_dev_st7701_t *st) {
  if (st == NULL) {
    return;
  }

  // A core can only disable its own interrupts, and on another, they'd run
  // on as it's freed
  if (st->irqs && get_core_num() != st->core) {
    sys_panicf("[st7701] deinit on core %u, but it runs on core %u", get_core_num(), st->core);
  }
  _dev_st7701_command(st, ST7701_DISPOFF, NULL, 0);
  _dev_st7701_command(st, ST7701_SLPIN, NULL, 0);
  _dev_st7701_free(st);
  _dev_st7701 = NULL;
}

///////////////////////////////////////////////////////////////////////////////
// METHODS

uint16_t *_dev_st7701_back(_dev_st7701_t *st) {
  if (st == NULL) {
    return NULL;
  }
  return st->lines == NULL ? st->framebuffer[0] : st->framebuffer[st->frame ^ 1u];
}

uint16_t *_dev_st7701_front(_dev_st7701_t *st) {
  return st == NULL ? NULL : st->framebuffer[st->frame];
}

void _dev_st7701_swap(_dev_st7701_t *st, uint16_t y, uint16_t rows) {
  if (st == NULL || st->lines == NULL) {
    return;
  }
  // What was drawn, written from the cache to PSRAM, where the stream reads it
  uint16_t *back = st->framebuffer[st->frame ^ 1u];
  if (rows > 0 && y < st->height) {
    rows = (uint16_t)(y + rows > st->height ? st->height - y : rows);
    uintptr_t offset = (uintptr_t)(back + (size_t)y * st->width) - XIP_BASE;
    xip_cache_clean_range(offset, (size_t)rows * st->width * sizeof(uint16_t));
  }
  st->pending = (int8_t)(st->frame ^ 1u);
}

void _dev_st7701_set_ready(_dev_st7701_t *st, void (*ready)(void *arg), void *arg) {
  if (st == NULL) {
    return;
  }
  // Its argument's left when it's cleared, so an interrupt which has read the
  // callback already doesn't call it with NULL; one which then comes late
  // finds the display gone, or another's, which is only asked if it's ready
  st->ready = NULL;
  if (ready != NULL) {
    st->ready_arg = arg;
    st->ready = ready;
  }
}

bool _dev_st7701_ready(_dev_st7701_t *st) {
  return st != NULL && st->pending < 0 && st->next == st->frame;
}

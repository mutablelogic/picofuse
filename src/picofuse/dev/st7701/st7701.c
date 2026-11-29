#include "st7701.h"
#include <picofuse/hw.h>
#include <picofuse/sys.h>

#include <hardware/clocks.h>
#include <hardware/dma.h>
#include <hardware/irq.h>
#include <hardware/pio.h>
#include <hardware/structs/xip.h>
#include <hardware/structs/xip_aux.h>
#include <hardware/xip_cache.h>
#include <pico/time.h>
#include <string.h>

#include "st7701_parallel.pio.h"
#include "st7701_timing.pio.h"

// An ST7701, after Pimoroni's driver for its Presto (github.com/pimoroni/presto,
// Copyright (c) 2024 Pimoroni Ltd, MIT licence, reproduced in full in
// NOTICE.md), whose init sequence, timing and PIO programs these are.
//
// The timing state machine runs the sync pins and the dot clock from words
// which an interrupt keeps its FIFO full of, four for each row: the front
// porch, HSYNC, the back porch and the display. At the back porch of a row
// which is shown, it raises PIO IRQ 4, which starts the parallel state machine
// on its row. One DMA channel feeds it a row, and chains to a second, which
// loads the first's read address from `next_line`, and so starts the next row,
// or stops, as writing NULL to a trigger doesn't start a channel. At the end
// of each row's display, IRQ 0 sets `next_line` to the row after the one being
// sent, and at the end of the frame IRQ 1 starts the frame again.

///////////////////////////////////////////////////////////////////////////////
// CONSTANTS

#define ST7701_PANEL_HEIGHT ST7701_PANEL_SIZE
#define ST7701_DATA_PINS 18u // of which the 16 nearest d0 are used
#define ST7701_SYNC_PINS 4u  // HSYNC, VSYNC, DE and the dot clock
#define ST7701_PIO_MAX_HZ 34000000u
#define ST7701_LINES 4u        // the ring of row buffers, at 480
#define ST7701_LINES_AHEAD 2u  // how far ahead of the row being sent they're filled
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
#define ST7701_IRQ_LINE 0xD000u     // IRQ 0, to the CPU: the next row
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
  int dma, dma_chain;
  int dma_fill; // at 480, copies rows from PSRAM into the ring
  bool irqs;
  uint core; // whose interrupts run it, which only it can disable

  uint16_t width, height;
  uint8_t row_shift; // rows are each sent 1 << row_shift times
  uint32_t div;      // the timing state machine's clock divider

  // At 240, the one framebuffer, in SRAM, and at 480, two in PSRAM, and the
  // ring of rows copied from them, in SRAM
  uint16_t *framebuffer[2];
  uint16_t *lines;

  // At 480: the framebuffer shown in this frame and the one chosen for the
  // next, and one waiting to be shown, or -1
  volatile uint8_t frame, next;
  volatile int8_t pending;

  // Read by the chained DMA channel, and written from the interrupts
  uint16_t *volatile next_line;

  // Only touched from the interrupts, once they're started
  uint16_t timing_row;
  uint8_t timing_phase;
  uint16_t display_row;
};

///////////////////////////////////////////////////////////////////////////////
// GLOBALS

// The one which is running, for the interrupts
static _dev_st7701_t *_dev_st7701 = NULL;

///////////////////////////////////////////////////////////////////////////////
// INTERRUPTS

// Fills the timing state machine's FIFO, whenever it isn't full
static void __not_in_flash_func(_dev_st7701_timing_isr)(void) {
  _dev_st7701_t *st = _dev_st7701;
  PIO pio = st->pio;
  uint sm = (uint)st->timing_sm;
  while (!pio_sm_is_tx_fifo_full(pio, sm)) {
    uint32_t row = st->timing_row;
    uint32_t word = row >= ST7701_V_PULSE ? ST7701_VSYNC_HIGH : 0;
    switch (st->timing_phase) {
    case 0: // front porch
      word |= ST7701_HSYNC_HIGH | ((ST7701_H_FRONT - 3u) << 16) | ST7701_NOP;
      break;
    case 1: // HSYNC
      word |= ((ST7701_H_PULSE - 3u) << 16) | ST7701_NOP;
      break;
    case 2: // back porch, which starts the parallel state machine on a row shown
      word |= ST7701_HSYNC_HIGH | ((ST7701_H_BACK - 3u) << 16);
      word |= (row >= ST7701_V_BACK && row < ST7701_V_DISPLAY) ? ST7701_IRQ_PARALLEL
                                                                 : ST7701_NOP;
      break;
    default: // display, and then the next row, or at the end, the next frame
      word |= ST7701_HSYNC_HIGH | ((ST7701_H_DISPLAY - 3u) << 16);
      if (row == ST7701_V_DISPLAY) {
        word |= ST7701_IRQ_FRAME;
      } else if (row >= ST7701_V_BACK - 1u && row < ST7701_V_DISPLAY) {
        word |= ST7701_IRQ_LINE;
      } else {
        word |= ST7701_NOP;
      }
      if (++st->timing_row >= ST7701_V_FRONT) {
        st->timing_row = 0;
      }
      break;
    }
    pio_sm_put(pio, sm, word);
    st->timing_phase = (uint8_t)((st->timing_phase + 1u) & 3u);
  }
}

// Copies a row of a framebuffer in PSRAM into its place in the ring, after the
// last, which has almost always finished: streamed from PSRAM in its idle
// cycles into the XIP stream FIFO, which a channel empties into the ring, so no
// DMA read ever waits for PSRAM. The stream reads PSRAM itself, not the cache,
// so what's drawn is cleaned from the cache before it's shown - see
// _dev_st7701_swap().
static void __not_in_flash_func(_dev_st7701_fill)(_dev_st7701_t *st, uint8_t fb, uint32_t row) {
  uint channel = (uint)st->dma_fill;
  while (dma_channel_is_busy(channel)) {
    tight_loop_contents();
  }
  dma_channel_set_write_addr(channel, st->lines + (row % ST7701_LINES) * st->width, true);
  xip_ctrl_hw->stream_addr = (uint32_t)(uintptr_t)(st->framebuffer[fb] + row * st->width);
  xip_ctrl_hw->stream_ctr = st->width / 2u;
}

// At 480, the row ST7701_LINES_AHEAD after the next: of this frame, or of the
// next, for which a framebuffer waiting to be shown is chosen at its first row
static void __not_in_flash_func(_dev_st7701_fill_ahead)(_dev_st7701_t *st, uint32_t row) {
  if (row < ST7701_PANEL_HEIGHT) {
    _dev_st7701_fill(st, st->frame, row);
    return;
  }
  row -= ST7701_PANEL_HEIGHT;
  if (row >= ST7701_LINES_AHEAD) {
    return;
  }
  if (row == 0 && st->pending >= 0) {
    st->next = (uint8_t)st->pending;
    st->pending = -1;
  }
  _dev_st7701_fill(st, st->next, row);
}

// The row after the one being sent, which the chained channel loads once it's
// sent, or NULL at the end, which stops it
static void __not_in_flash_func(_dev_st7701_line)(_dev_st7701_t *st) {
  pio_interrupt_clear(st->pio, 0);
  uint32_t row = ++st->display_row;
  if (st->lines == NULL) {
    st->next_line = row >= ST7701_PANEL_HEIGHT
                        ? NULL
                        : st->framebuffer[0] + (size_t)st->width * (row >> st->row_shift);
    return;
  }
  st->next_line = row >= ST7701_PANEL_HEIGHT ? NULL : st->lines + (row % ST7701_LINES) * st->width;
  _dev_st7701_fill_ahead(st, row + ST7701_LINES_AHEAD);
}

// The frame again: the parallel state machine restarted, at its start with an
// empty FIFO, and the first row queued, which it waits for IRQ 4 to send.
// pio_sm_restart() empties its shift registers without an instruction which
// could stall, keeping Y, and a jmp can't.
static void __not_in_flash_func(_dev_st7701_frame)(_dev_st7701_t *st) {
  pio_interrupt_clear(st->pio, 1);
  uint sm = (uint)st->parallel_sm;
  st->next_line = NULL;
  dma_channel_abort((uint)st->dma);
  pio_sm_set_enabled(st->pio, sm, false);
  pio_sm_clear_fifos(st->pio, sm);
  pio_sm_restart(st->pio, sm);
  pio_sm_exec(st->pio, sm, pio_encode_jmp((uint)st->parallel_offset));
  pio_sm_set_enabled(st->pio, sm, true);
  st->display_row = 0;
  uint16_t *first = st->framebuffer[0];
  if (st->lines != NULL) {
    // Its first rows were filled at the end of the last, from the framebuffer
    // chosen then, and the next is filled now
    st->frame = st->next;
    first = st->lines;
    _dev_st7701_fill_ahead(st, ST7701_LINES_AHEAD);
  }
  st->next_line = first;
  dma_channel_set_read_addr((uint)st->dma, first, true);
}

static void __not_in_flash_func(_dev_st7701_line_isr)(void) {
  _dev_st7701_t *st = _dev_st7701;
  if (st->pio->irq & 0x2u) {
    _dev_st7701_frame(st);
  } else {
    _dev_st7701_line(st);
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
  _ST7701_CMD(st, ST7701_RGBCTRL, "\x80\x2e\x0e"); // HV mode, back porches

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

// A PIO block whose pins start at 0, with both its interrupts free, and room for
// both programs and two state machines
static bool _dev_st7701_claim_pio(_dev_st7701_t *st) {
  for (uint i = 0; i < NUM_PIOS; i++) {
    PIO pio = pio_get_instance(i);
    if (pio_get_gpio_base(pio) != 0 || irq_has_handler(PIO_IRQ_NUM(pio, 0)) ||
        irq_has_handler(PIO_IRQ_NUM(pio, 1))) {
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

  // Which stalls with its FIFO empty until its interrupt is enabled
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

// A row a transfer, two pixels at a time, each chained to one which loads the
// next row's address
static bool _dev_st7701_start_dma(_dev_st7701_t *st) {
  st->dma = dma_claim_unused_channel(false);
  st->dma_chain = st->dma < 0 ? -1 : dma_claim_unused_channel(false);
  if (st->dma_chain < 0) {
    return false;
  }
  if (st->lines != NULL) {
    st->dma_fill = dma_claim_unused_channel(false);
    if (st->dma_fill < 0) {
      return false;
    }
    dma_channel_config c = dma_channel_get_default_config((uint)st->dma_fill);
    channel_config_set_transfer_data_size(&c, DMA_SIZE_32);
    channel_config_set_read_increment(&c, false);
    channel_config_set_write_increment(&c, true);
    channel_config_set_dreq(&c, DREQ_XIP_STREAM);
    dma_channel_configure((uint)st->dma_fill, &c, st->lines, &xip_aux_hw->stream,
                          st->width / 2u, false);
  }
  uint sm = (uint)st->parallel_sm;
  dma_channel_config c = dma_channel_get_default_config((uint)st->dma);
  channel_config_set_transfer_data_size(&c, DMA_SIZE_32);
  channel_config_set_dreq(&c, pio_get_dreq(st->pio, sm, true));
  channel_config_set_chain_to(&c, (uint)st->dma_chain);
  // Before the channel filling rows from PSRAM, whose reads can wait, so the
  // FIFO, of only a few pixels, never runs dry
  channel_config_set_high_priority(&c, true);
  dma_channel_configure((uint)st->dma, &c, &st->pio->txf[sm], NULL, st->width / 2u, false);

  c = dma_channel_get_default_config((uint)st->dma_chain);
  channel_config_set_transfer_data_size(&c, DMA_SIZE_32);
  channel_config_set_read_increment(&c, false);
  channel_config_set_high_priority(&c, true);
  dma_channel_configure((uint)st->dma_chain, &c, &dma_hw->ch[st->dma].al3_read_addr_trig,
                        (const void *)&st->next_line, 1, false);
  return true;
}

// The interrupts on this core: the timing state machine's FIFO not full on one
// of the block's lines, and IRQ 0 and 1 on the other
static void _dev_st7701_start_irqs(_dev_st7701_t *st) {
  uint timing_irq = PIO_IRQ_NUM(st->pio, 1);
  uint line_irq = PIO_IRQ_NUM(st->pio, 0);
  pio_set_irq1_source_enabled(st->pio,
                              pio_get_tx_fifo_not_full_interrupt_source((uint)st->timing_sm),
                              true);
  irq_set_exclusive_handler(timing_irq, _dev_st7701_timing_isr);
  irq_set_priority(timing_irq, ST7701_IRQ_PRIORITY);
  pio_set_irq0_source_enabled(st->pio, pis_interrupt0, true);
  pio_set_irq0_source_enabled(st->pio, pis_interrupt1, true);
  irq_set_exclusive_handler(line_irq, _dev_st7701_line_isr);
  irq_set_priority(line_irq, ST7701_IRQ_PRIORITY);
  st->irqs = true;
  st->core = get_core_num();
  irq_set_enabled(line_irq, true);
  irq_set_enabled(timing_irq, true);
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

// At 240, one framebuffer in SRAM; at 480, two in PSRAM and the ring of rows
static bool _dev_st7701_alloc(_dev_st7701_t *st) {
  size_t pixels = (size_t)st->width * st->height;
  if (st->row_shift != 0) {
    st->framebuffer[0] = st->framebuffer[1] = sys_calloc(pixels, sizeof(uint16_t));
    return st->framebuffer[0] != NULL;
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
  return true;
}

static void _dev_st7701_free(_dev_st7701_t *st) {
  if (st->irqs) {
    uint timing_irq = PIO_IRQ_NUM(st->pio, 1);
    uint line_irq = PIO_IRQ_NUM(st->pio, 0);
    irq_set_enabled(timing_irq, false);
    irq_set_enabled(line_irq, false);
    pio_set_irq1_source_enabled(
        st->pio, pio_get_tx_fifo_not_full_interrupt_source((uint)st->timing_sm), false);
    pio_set_irq0_source_enabled(st->pio, pis_interrupt0, false);
    pio_set_irq0_source_enabled(st->pio, pis_interrupt1, false);
    irq_remove_handler(timing_irq, _dev_st7701_timing_isr);
    irq_remove_handler(line_irq, _dev_st7701_line_isr);
    pio_interrupt_clear(st->pio, 0);
    pio_interrupt_clear(st->pio, 1);
  }
  if (st->dma >= 0) {
    // Its chain stops at NULL, and an abort can trigger the chain
    st->next_line = NULL;
    do {
      dma_channel_abort((uint)st->dma);
    } while (dma_channel_is_busy((uint)st->dma) ||
             (st->dma_chain >= 0 && dma_channel_is_busy((uint)st->dma_chain)));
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
  for (int i = 0; i < 3; i++) {
    int channel = i == 0 ? st->dma : i == 1 ? st->dma_chain : st->dma_fill;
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
  st->dma = st->dma_chain = st->dma_fill = -1;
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
    ok = _dev_st7701_start_dma(st);
  }
  if (!ok) {
    _dev_st7701_free(st);
    return NULL;
  }

  // The state machines stall until the panel's set up, and then they're fed
  _dev_st7701_start_pio(st, config->d0, config->hsync);
  _dev_st7701_setup(st, config->rotation);
  _dev_st7701 = st;
  _dev_st7701_start_irqs(st);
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

bool _dev_st7701_ready(_dev_st7701_t *st) {
  return st != NULL && st->pending < 0 && st->next == st->frame;
}


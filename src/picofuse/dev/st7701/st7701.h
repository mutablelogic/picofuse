#pragma once
#include <stdbool.h>
#include <stdint.h>

// An ST7701 panel on an RP2350, private to the boards which have one, such as
// dev/pimoroni/presto.c: set up over a 3-wire, 9-bit serial bus, and then fed
// continuously from a framebuffer over a 16-bit parallel RGB bus, by PIO and
// DMA, from the interrupts of the core which starts it. Only one at a time.
//
// At 240x240, one framebuffer in SRAM is shown as it's drawn, each pixel
// doubled across and down. At 480x480, two framebuffers in PSRAM take turns:
// one is shown while the other is drawn, and they swap at the end of a frame.
// Each row is streamed from PSRAM into a ring of row buffers in SRAM, 30 rows
// ahead of the one being sent, so the panel never waits for PSRAM.

///////////////////////////////////////////////////////////////////////////////
// CONSTANTS

// The panel's own size, and the dot clocks and rows in a frame
#define ST7701_PANEL_SIZE 480u
#define ST7701_FRAME_DOTS (530u * 498u)

///////////////////////////////////////////////////////////////////////////////
// TYPES

typedef struct {
  uint8_t d0;    // the first of the data pins, of which the two above 16 are held low
  uint8_t hsync; // HSYNC, and VSYNC, DE and the dot clock on the pins after it
  uint8_t sck;   // the serial bus's clock, data and chip select
  uint8_t sda;
  uint8_t cs;
  uint16_t size;       // 240, doubled to the panel, or 480
  uint16_t rotation;   // 0 or 180, which the panel mirrors itself
} _dev_st7701_config_t;

typedef struct _dev_st7701_t _dev_st7701_t;

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

// Returns the panel, showing black, or NULL if its pins, a PIO block with its
// interrupts, DMA channels, or memory for its framebuffers aren't free
_dev_st7701_t *_dev_st7701_init(const _dev_st7701_config_t *config);

// Stops it and turns the panel off, on the core which started it
void _dev_st7701_deinit(_dev_st7701_t *st7701);

///////////////////////////////////////////////////////////////////////////////
// METHODS

// The framebuffer to draw into, size by size RGB565 pixels, in rows of
// size * 2 bytes: at 240, the one which is shown; at 480, the one which isn't
uint16_t *_dev_st7701_back(_dev_st7701_t *st7701);

// The framebuffer which is shown, which is the back one at 240
uint16_t *_dev_st7701_front(_dev_st7701_t *st7701);

// Shows the back framebuffer from the next frame, at 480, after which they've
// swapped once _dev_st7701_ready() is true, with rows from y which were drawn
// cleaned from the cache first. Nothing at 240.
void _dev_st7701_swap(_dev_st7701_t *st7701, uint16_t y, uint16_t rows);

// Calls @p ready with @p arg once each swap has happened, at 480, from a
// low-priority interrupt on the core which started it, or nothing if it's
// NULL, which it's set to before what it's given goes. A call which was
// starting as it's cleared may still come, with the last @p arg.
void _dev_st7701_set_ready(_dev_st7701_t *st7701, void (*ready)(void *arg), void *arg);

// Whether the last swap has happened, so the back framebuffer can be drawn
bool _dev_st7701_ready(_dev_st7701_t *st7701);

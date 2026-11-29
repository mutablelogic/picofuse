#pragma once
#include <stdbool.h>
#include <stdint.h>

// An ST7701 panel on an RP2350, private to the boards which have one, such as
// dev/pimoroni/presto.c: set up over a 3-wire, 9-bit serial bus, and then fed
// continuously from a framebuffer over a 16-bit parallel RGB bus, by PIO and
// DMA, from the interrupts of the core which starts it. Only one at a time.

///////////////////////////////////////////////////////////////////////////////
// TYPES

typedef struct {
  uint8_t d0;    // the first of the data pins, of which the two above 16 are held low
  uint8_t hsync; // HSYNC, and VSYNC, DE and the dot clock on the pins after it
  uint8_t sck;   // the serial bus's clock, data and chip select
  uint8_t sda;
  uint8_t cs;
  uint16_t width; // 240, which is doubled across and down to the panel's 480
  uint16_t height;
  uint16_t rotation; // 0 or 180, which the panel mirrors itself
} _dev_st7701_config_t;

typedef struct _dev_st7701_t _dev_st7701_t;

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

// Returns the panel, showing its framebuffer, which is black, or NULL if its
// pins, a PIO block with its interrupts, or DMA channels aren't free
_dev_st7701_t *_dev_st7701_init(const _dev_st7701_config_t *config);

// Stops it and turns the panel off
void _dev_st7701_deinit(_dev_st7701_t *st7701);

///////////////////////////////////////////////////////////////////////////////
// METHODS

// The framebuffer, which is shown as it's drawn into: width by height RGB565
// pixels, in rows of width * 2 bytes
uint16_t *_dev_st7701_framebuffer(_dev_st7701_t *st7701);

#pragma once
#include <picofuse/hw.h>
#include <picofuse/pix.h>
#include <picofuse/sys.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// A display controller with the MIPI DBI command set over SPI, as the ILI9341
// and ST7789 have: a command byte with /DC low, and its arguments and pixels
// with /DC high, a window set with column and page address set (2Ah, 2Bh),
// and pixels written with memory write (2Ch), RGB565 big-endian. Private to
// the drivers in src/picofuse/dev.

#define DEV_DBI_NOP 0x00u
#define DEV_DBI_CASET 0x2Au
#define DEV_DBI_RASET 0x2Bu
#define DEV_DBI_RAMWR 0x2Cu

typedef struct {
  hw_deviceio_t *device;
  hw_gpio_t *cs_pin;  // or NULL, when the device's own chip select pulses for
                      // each transfer: otherwise this holds it low through a
                      // command and its arguments, and the pixels after a window
  hw_gpio_t *dc_pin;
  hw_gpio_t *rst_pin; // or NULL
  hw_gpio_t *te_pin;  // the tearing signal, or NULL: with it, on a Pico, a
                      // display's pixels are sent from the start of a refresh
  sys_atomic_t te;    // set by its callback as it rises
  pix_size_t size;    // at its rotation
  bool transpose;     // its rows sent as the controller's columns, and its
                      // columns as rows, as the controller isn't exchanging them
                      // itself: so they're sent in the order it refreshes
  uint16_t x_offset;  // of the panel's pixels in the controller's memory, at its
  uint16_t y_offset;  // rotation (transposed, if it is), for a panel smaller
                      // than the controller's
} _dev_dbi_t;

// Writes a command, and its arguments if there are any, in pieces Linux's
// spidev takes, within the one chip select if it's the driver's
bool _dev_dbi_command(_dev_dbi_t *dbi, uint8_t cmd, const uint8_t *args, size_t argc);

// Sets the window which the pixels written next fill, at the panel's offset,
// ending with memory write, so /DC is high and the controller's ready for them,
// with the chip select, and the device, held until _dev_dbi_end(), or by a
// chain of transfers in the background which sends the pixels. If it's
// transposed, so is the window, and they're sent a column at a time.
bool _dev_dbi_set_window(_dev_dbi_t *dbi, uint16_t x, uint16_t y, uint16_t w, uint16_t h);

// The same, without memory write, which the chain sends: /DC's low
bool _dev_dbi_window(_dev_dbi_t *dbi, uint16_t x, uint16_t y, uint16_t w, uint16_t h);

// Writes a command, and holds the chip select, and the device, for its data,
// which _dev_dbi_data() sends in pieces, until _dev_dbi_end()
bool _dev_dbi_begin(_dev_dbi_t *dbi, uint8_t cmd);

// Sends a piece of the data after _dev_dbi_begin(), of no more than Linux's
// spidev takes in one transfer, 4096 bytes
bool _dev_dbi_data(_dev_dbi_t *dbi, const uint8_t *data, size_t n);

// Ends the pixels after a window, or the data after _dev_dbi_begin(), from the
// thread which started them: the chip select released, and the device let go
void _dev_dbi_end(_dev_dbi_t *dbi);

// Releases the chip select, at the end of pixels sent in the background,
// whose chain holds the device. Safe from an interrupt.
void _dev_dbi_deselect(_dev_dbi_t *dbi);

// Writes a bitmap of RGB565 pixels which are big-endian already, within the
// panel's bounds
bool _dev_dbi_write(_dev_dbi_t *dbi, pix_point_t origin, const pix_bitmap_t *bitmap);

// A pix display for the controller, which sends the area which changed in the
// background - see display.c
pix_display_t *_dev_dbi_display(_dev_dbi_t *dbi);

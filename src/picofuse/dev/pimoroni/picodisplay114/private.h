#pragma once
#include <picofuse/dev/pimoroni/picodisplay.h>

// What differs between the Pico Display Packs: the panel's size in portrait,
// SPI0's MISO, which none of them use, and the RGB LED's pins. The rest are
// the same: SPI0 on GP16 to GP20, and the buttons on GP12 to GP15.

#define _DEV_PICODISPLAY_NO_MISO 0xFFu

typedef struct {
  uint16_t width, height;
  uint8_t miso; // or _DEV_PICODISPLAY_NO_MISO, leaving it free
  uint8_t led[3];
} _dev_picodisplay_model_t;

dev_picodisplay_t *_dev_picodisplay_init(const _dev_picodisplay_model_t *model,
                                         uint16_t rotation);

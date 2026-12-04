#pragma once
#include <picofuse/dev/pimoroni/picodisplay.h>

// What differs between the Pico Display Packs: the panel's size in portrait,
// and the RGB LED's pins. The rest are the same: SPI0 on GP16 to GP20, without
// MISO, and the buttons on GP12 to GP15.

typedef struct {
  uint16_t width, height;
  uint8_t led[3];
} _dev_picodisplay_model_t;

dev_picodisplay_t *_dev_picodisplay_init(const _dev_picodisplay_model_t *model,
                                         uint16_t rotation);

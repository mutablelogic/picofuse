#include "../picodisplay114/private.h"

// Pimoroni's Pico Display Pack 2.8": a 240x320 ST7789V, with the RGB LED on
// GP26, GP27 and GP28. GP4 and GP5 are its QW/ST connector's I2C, so it has no
// MISO, and GP21, the panel's tearing signal, is left free.

static const _dev_picodisplay_model_t _picodisplay_28 = {
    .width = 240, .height = 320, .miso = _DEV_PICODISPLAY_NO_MISO, .led = {26, 27, 28}};

dev_picodisplay_t *dev_picodisplay28_init(uint16_t rotation) {
  return _dev_picodisplay_init(&_picodisplay_28, rotation);
}

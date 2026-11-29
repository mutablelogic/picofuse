#include "private.h"
#include <string.h>

// One bit a pixel, row by row, the leftmost pixel in a byte's most significant
// bit, and 1 white. A color is white if it's at least half as bright as white,
// weighted for how much brighter green looks than red or blue, as LEDs which
// have no color take one (see hw_led_set_color()).

static inline bool _pix_mono_white(pix_color_t color) {
  uint32_t luma = 2u * pix_color_r(color) + 7u * pix_color_g(color) + 1u * pix_color_b(color);
  return 2u * luma >= 10u * 255u; // half of white's, 2550
}

static inline uint8_t *_pix_mono_byte(const pix_bitmap_t *bitmap, int x, int y) {
  return (uint8_t *)bitmap->data + (size_t)y * bitmap->stride + (size_t)x / 8;
}

static inline bool _pix_mono_get(const pix_bitmap_t *bitmap, int x, int y) {
  return (*_pix_mono_byte(bitmap, x, y) >> (7 - (x & 7))) & 1u;
}

static inline void _pix_mono_put(pix_bitmap_t *bitmap, int x, int y, bool white) {
  uint8_t *p = _pix_mono_byte(bitmap, x, y);
  uint8_t bit = (uint8_t)(0x80u >> (x & 7));
  *p = white ? (uint8_t)(*p | bit) : (uint8_t)(*p & ~bit);
}

// Whether a pixel is white once a color's drawn on it: overwritten, or blended
// onto it, which a transparent color doesn't change
static inline bool _pix_mono_result(const pix_bitmap_t *bitmap, int x, int y,
                                    pix_color_t color) {
  uint8_t a = pix_color_a(color);
  if (bitmap->op == PIX_SET || a == 255) {
    return _pix_mono_white(color);
  }
  pix_color_t dst = _pix_mono_get(bitmap, x, y) ? PIX_COLOR_WHITE : PIX_COLOR_BLACK;
  return _pix_mono_white(pix_color_blend(color, dst));
}

pix_color_t _pix_bitmap_mono_get_pixel(const pix_bitmap_t *bitmap, pix_point_t point) {
  return _pix_mono_get(bitmap, point.x, point.y) ? PIX_COLOR_WHITE : PIX_COLOR_BLACK;
}

void _pix_bitmap_mono_set_pixel(pix_bitmap_t *bitmap, pix_point_t point, pix_color_t color) {
  if (bitmap->op == PIX_BLEND && pix_color_a(color) == 0) {
    return; // Fully transparent - destination unchanged.
  }
  _pix_mono_put(bitmap, point.x, point.y, _pix_mono_result(bitmap, point.x, point.y, color));
}

void _pix_bitmap_mono_fill_rect(pix_bitmap_t *bitmap, pix_point_t origin, pix_size_t size,
                                pix_color_t color) {
  uint8_t a = pix_color_a(color);
  if (bitmap->op == PIX_BLEND && a == 0) {
    return; // Fully transparent - no-op.
  }

  // Blending a translucent color depends on each pixel
  if (bitmap->op == PIX_BLEND && a != 255) {
    for (uint16_t dy = 0; dy < size.h; dy++) {
      for (uint16_t dx = 0; dx < size.w; dx++) {
        int x = origin.x + dx, y = origin.y + dy;
        _pix_mono_put(bitmap, x, y, _pix_mono_result(bitmap, x, y, color));
      }
    }
    return;
  }

  // Otherwise every pixel is the same: the bits of the bytes at either end,
  // and whole bytes between
  bool white = _pix_mono_white(color);
  int x0 = origin.x, x1 = origin.x + size.w; // x1 is past the last
  for (uint16_t dy = 0; dy < size.h; dy++) {
    int y = origin.y + dy;
    int x = x0;
    while (x < x1 && (x & 7) != 0) {
      _pix_mono_put(bitmap, x++, y, white);
    }
    int whole = (x1 - x) / 8;
    if (whole > 0) {
      memset(_pix_mono_byte(bitmap, x, y), white ? 0xFF : 0x00, (size_t)whole);
      x += whole * 8;
    }
    while (x < x1) {
      _pix_mono_put(bitmap, x++, y, white);
    }
  }
}

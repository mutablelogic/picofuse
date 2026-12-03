#include "private.h"
#include <string.h>

// Four bits a pixel, row by row, the leftmost pixel in a byte's high nibble,
// and 0 black and 15 white. A color's gray is its brightness, weighted as
// PIX_FMT_MONO's (see mono.c), in sixteen steps, the nearest.

static inline uint8_t _pix_gray4_level(pix_color_t color) {
  uint32_t luma = 2u * pix_color_r(color) + 7u * pix_color_g(color) + 1u * pix_color_b(color);
  return (uint8_t)((luma * 15u + 1275u) / 2550u); // of white's 2550, rounded
}

static inline pix_color_t _pix_gray4_color(uint8_t level) {
  uint8_t v = (uint8_t)(level * 17u);
  return PIX_COLOR_RGB(v, v, v);
}

static inline uint8_t *_pix_gray4_byte(const pix_bitmap_t *bitmap, int x, int y) {
  return (uint8_t *)bitmap->data + (size_t)y * bitmap->stride + (size_t)x / 2;
}

static inline uint8_t _pix_gray4_get(const pix_bitmap_t *bitmap, int x, int y) {
  uint8_t b = *_pix_gray4_byte(bitmap, x, y);
  return (x & 1) != 0 ? (uint8_t)(b & 0x0Fu) : (uint8_t)(b >> 4);
}

static inline void _pix_gray4_put(pix_bitmap_t *bitmap, int x, int y, uint8_t level) {
  uint8_t *p = _pix_gray4_byte(bitmap, x, y);
  *p = (x & 1) != 0 ? (uint8_t)((*p & 0xF0u) | level) : (uint8_t)((*p & 0x0Fu) | (level << 4));
}

// A pixel's gray once a color's drawn on it: overwritten, or blended onto it,
// which a transparent color doesn't change
static inline uint8_t _pix_gray4_result(const pix_bitmap_t *bitmap, int x, int y,
                                        pix_color_t color) {
  if (bitmap->op == PIX_SET || pix_color_a(color) == 255) {
    return _pix_gray4_level(color);
  }
  return _pix_gray4_level(pix_color_blend(color, _pix_gray4_color(_pix_gray4_get(bitmap, x, y))));
}

pix_color_t _pix_bitmap_gray4_get_pixel(const pix_bitmap_t *bitmap, pix_point_t point) {
  return _pix_gray4_color(_pix_gray4_get(bitmap, point.x, point.y));
}

void _pix_bitmap_gray4_set_pixel(pix_bitmap_t *bitmap, pix_point_t point, pix_color_t color) {
  if (bitmap->op == PIX_BLEND && pix_color_a(color) == 0) {
    return; // Fully transparent - destination unchanged.
  }
  _pix_gray4_put(bitmap, point.x, point.y, _pix_gray4_result(bitmap, point.x, point.y, color));
}

void _pix_bitmap_gray4_fill_rect(pix_bitmap_t *bitmap, pix_point_t origin, pix_size_t size,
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
        _pix_gray4_put(bitmap, x, y, _pix_gray4_result(bitmap, x, y, color));
      }
    }
    return;
  }

  // Otherwise every pixel is the same: a nibble at either end, and whole
  // bytes between
  uint8_t level = _pix_gray4_level(color);
  int x0 = origin.x, x1 = origin.x + size.w; // x1 is past the last
  for (uint16_t dy = 0; dy < size.h; dy++) {
    int y = origin.y + dy;
    int x = x0;
    if (x < x1 && (x & 1) != 0) {
      _pix_gray4_put(bitmap, x++, y, level);
    }
    int whole = (x1 - x) / 2;
    if (whole > 0) {
      memset(_pix_gray4_byte(bitmap, x, y), level * 0x11, (size_t)whole);
      x += whole * 2;
    }
    if (x < x1) {
      _pix_gray4_put(bitmap, x, y, level);
    }
  }
}

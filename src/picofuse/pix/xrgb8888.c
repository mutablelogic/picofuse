#include "private.h"

// DRM's XRGB8888: a little-endian 32-bit 0xXXRRGGBB, so the bytes are blue,
// green, red and one which is unused, written as 0. It has no alpha, so it
// reads back opaque, and is written a byte at a time to suit any byte order.

static inline pix_color_t _pix_xrgb8888_read(const uint8_t *p) {
  return PIX_COLOR_RGBA(p[2], p[1], p[0], 255);
}

static inline void _pix_xrgb8888_write(uint8_t *p, pix_color_t color) {
  p[0] = pix_color_b(color);
  p[1] = pix_color_g(color);
  p[2] = pix_color_r(color);
  p[3] = 0;
}

pix_color_t _pix_bitmap_xrgb8888_get_pixel(const pix_bitmap_t *bitmap,
                                           pix_point_t point) {
  const uint8_t *p = (const uint8_t *)bitmap->data +
                     (size_t)point.y * bitmap->stride + (size_t)point.x * 4;
  return _pix_xrgb8888_read(p);
}

void _pix_bitmap_xrgb8888_set_pixel(pix_bitmap_t *bitmap, pix_point_t point,
                                    pix_color_t color) {
  uint8_t *p = (uint8_t *)bitmap->data + (size_t)point.y * bitmap->stride +
              (size_t)point.x * 4;

  if (bitmap->op == PIX_BLEND) {
    uint8_t a = pix_color_a(color);
    if (a == 0) {
      return; // Fully transparent - destination unchanged.
    }
    if (a != 255) {
      color = pix_color_blend(color, _pix_xrgb8888_read(p));
    }
  }
  _pix_xrgb8888_write(p, color);
}

void _pix_bitmap_xrgb8888_fill_rect(pix_bitmap_t *bitmap, pix_point_t origin,
                                    pix_size_t size, pix_color_t color) {
  uint8_t a = pix_color_a(color);
  if (bitmap->op == PIX_BLEND && a == 0) {
    return; // Fully transparent - no-op.
  }

  // Overwriting, or blending an opaque color, writes the same bytes to every
  // pixel; otherwise each is blended with what's there
  bool overwrite = bitmap->op == PIX_SET || a == 255;
  for (uint16_t dy = 0; dy < size.h; dy++) {
    uint8_t *p = (uint8_t *)bitmap->data +
                (size_t)(origin.y + dy) * bitmap->stride + (size_t)origin.x * 4;
    for (uint16_t dx = 0; dx < size.w; dx++) {
      _pix_xrgb8888_write(p, overwrite ? color
                                       : pix_color_blend(color, _pix_xrgb8888_read(p)));
      p += 4;
    }
  }
}

#include "private.h"
#include <string.h>

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

static inline bool _pix_bitmap_in_bounds(const pix_bitmap_t *bitmap,
                                         pix_point_t point) {
  return bitmap != NULL && point.x >= 0 && point.y >= 0 &&
         (uint16_t)point.x < bitmap->size.w &&
         (uint16_t)point.y < bitmap->size.h;
}

// General (non-axis-aligned) case for pix_bitmap_draw_line() - a plain
// integer Bresenham walk, one pix_bitmap_set_pixel() call per point. There's
// no bulk-write shortcut here the way fill_rect() has memset(): a diagonal
// line's pixels aren't contiguous in memory, so this is already about as
// fast as the direct-memory path gets - set_pixel() itself already carries
// the bounds-check/ops-dispatch/blend logic, no need to duplicate any of it
// here.
static void _pix_bitmap_draw_line(pix_bitmap_t *bitmap, pix_point_t a,
                                  pix_point_t b, pix_color_t color) {
  int32_t x0 = a.x, y0 = a.y, x1 = b.x, y1 = b.y;
  int32_t dx = x1 > x0 ? x1 - x0 : x0 - x1;
  int32_t sx = x0 < x1 ? 1 : -1;
  int32_t dy = -(y1 > y0 ? y1 - y0 : y0 - y1);
  int32_t sy = y0 < y1 ? 1 : -1;
  int32_t error = dx + dy;

  for (;;) {
    pix_bitmap_set_pixel(bitmap, (pix_point_t){.x = (int16_t)x0, .y = (int16_t)y0},
                         color);
    if (x0 == x1 && y0 == y1) {
      return;
    }
    int32_t e2 = 2 * error;
    if (e2 >= dy) {
      error += dy;
      x0 += sx;
    }
    if (e2 <= dx) {
      error += dx;
      y0 += sy;
    }
  }
}

// Bytes a pixel, or 0 for MONO, whose pixels are bits
static size_t _pix_format_bytes(pix_format_t fmt) {
  switch (fmt) {
  case PIX_FMT_RGBA32:
  case PIX_FMT_XRGB8888:
    return 4;
  case PIX_FMT_RGB888:
    return 3;
  case PIX_FMT_RGB565:
    return 2;
  case PIX_FMT_MONO:
    return 0;
  }
  return 0;
}

// Clips one side of a blit to its bitmap, moving the other side's origin, and
// the size, to match. False if nothing's left.
static bool _pix_blit_clip(pix_size_t bounds, int32_t *x, int32_t *y, int32_t *ox,
                           int32_t *oy, int32_t *w, int32_t *h) {
  if (*x < 0) {
    *ox -= *x;
    *w += *x;
    *x = 0;
  }
  if (*y < 0) {
    *oy -= *y;
    *h += *y;
    *y = 0;
  }
  if (*x + *w > bounds.w) {
    *w = bounds.w - *x;
  }
  if (*y + *h > bounds.h) {
    *h = bounds.h - *y;
  }
  return *w > 0 && *h > 0;
}

// Rows of whole bytes, when the formats match and compositing changes nothing:
// memmove() takes care of an overlap within a row, and rows are copied bottom
// up when the destination's below the source in the same memory
static bool _pix_blit_rows(pix_bitmap_t *dst, int32_t dx, int32_t dy,
                           const pix_bitmap_t *src, int32_t sx, int32_t sy, int32_t w,
                           int32_t h) {
  if (dst->data == NULL || src->data == NULL || dst->fmt != src->fmt ||
      (dst->ops != NULL && dst->ops->set_pixel != NULL) ||
      (src->ops != NULL && src->ops->get_pixel != NULL) ||
      (dst->op == PIX_BLEND && src->fmt == PIX_FMT_RGBA32)) {
    return false;
  }
  size_t bytes = _pix_format_bytes(src->fmt);
  size_t row;
  if (bytes == 0) {
    // MONO: whole bytes only
    if (dx % 8 != 0 || sx % 8 != 0 || w % 8 != 0) {
      return false;
    }
    dx /= 8;
    sx /= 8;
    row = (size_t)w / 8;
    bytes = 1;
  } else {
    row = (size_t)w * bytes;
  }
  bool up = dst->data == src->data && dy > sy;
  for (int32_t i = 0; i < h; i++) {
    int32_t r = up ? h - 1 - i : i;
    uint8_t *to = (uint8_t *)dst->data + (size_t)(dy + r) * dst->stride + (size_t)dx * bytes;
    const uint8_t *from =
        (const uint8_t *)src->data + (size_t)(sy + r) * src->stride + (size_t)sx * bytes;
    memmove(to, from, row);
  }
  return true;
}

///////////////////////////////////////////////////////////////////////////////
// PUBLIC METHODS

pix_color_t pix_bitmap_get_pixel(const pix_bitmap_t *bitmap, pix_point_t point) {
  if (!_pix_bitmap_in_bounds(bitmap, point)) {
    return PIX_COLOR_NONE;
  }
  if (bitmap->ops != NULL && bitmap->ops->get_pixel != NULL) {
    return bitmap->ops->get_pixel(bitmap, point);
  }
  if (bitmap->data == NULL) {
    return PIX_COLOR_NONE;
  }
  switch (bitmap->fmt) {
  case PIX_FMT_RGBA32:
    return _pix_bitmap_rgba32_get_pixel(bitmap, point);
  case PIX_FMT_RGB888:
    return _pix_bitmap_rgb888_get_pixel(bitmap, point);
  case PIX_FMT_RGB565:
    return _pix_bitmap_rgb565_get_pixel(bitmap, point);
  case PIX_FMT_MONO:
    return _pix_bitmap_mono_get_pixel(bitmap, point);
  case PIX_FMT_XRGB8888:
    return _pix_bitmap_xrgb8888_get_pixel(bitmap, point);
  }
  return PIX_COLOR_NONE;
}

void pix_bitmap_set_pixel(pix_bitmap_t *bitmap, pix_point_t point,
                          pix_color_t color) {
  if (!_pix_bitmap_in_bounds(bitmap, point)) {
    return;
  }
  if (bitmap->ops != NULL && bitmap->ops->set_pixel != NULL) {
    bitmap->ops->set_pixel(bitmap, point, color);
    return;
  }
  if (bitmap->data == NULL) {
    return;
  }
  switch (bitmap->fmt) {
  case PIX_FMT_RGBA32:
    _pix_bitmap_rgba32_set_pixel(bitmap, point, color);
    return;
  case PIX_FMT_RGB888:
    _pix_bitmap_rgb888_set_pixel(bitmap, point, color);
    return;
  case PIX_FMT_RGB565:
    _pix_bitmap_rgb565_set_pixel(bitmap, point, color);
    return;
  case PIX_FMT_MONO:
    _pix_bitmap_mono_set_pixel(bitmap, point, color);
    return;
  case PIX_FMT_XRGB8888:
    _pix_bitmap_xrgb8888_set_pixel(bitmap, point, color);
    return;
  }
}

void pix_bitmap_fill_rect(pix_bitmap_t *bitmap, pix_point_t origin,
                          pix_size_t size, pix_color_t color) {
  if (bitmap == NULL) {
    return;
  }
  if (bitmap->ops != NULL && bitmap->ops->fill_rect != NULL) {
    bitmap->ops->fill_rect(bitmap, origin, size, color);
    return;
  }

  // Clip to bitmap bounds - the per-format fill_rect()s below trust
  // origin/size are already valid, unlike pix_bitmap_set_pixel() (which
  // bounds-checks every call on its own).
  int32_t x0 = origin.x < 0 ? 0 : origin.x;
  int32_t y0 = origin.y < 0 ? 0 : origin.y;
  int32_t x1 = origin.x + (int32_t)size.w;
  int32_t y1 = origin.y + (int32_t)size.h;
  if (x1 > bitmap->size.w) {
    x1 = bitmap->size.w;
  }
  if (y1 > bitmap->size.h) {
    y1 = bitmap->size.h;
  }
  if (x0 >= x1 || y0 >= y1) {
    return; // Empty, or entirely outside the bitmap.
  }
  origin = (pix_point_t){.x = (int16_t)x0, .y = (int16_t)y0};
  size = (pix_size_t){.w = (uint16_t)(x1 - x0), .h = (uint16_t)(y1 - y0)};

  if (bitmap->data == NULL) {
    // No raw memory to bulk-write - an ops-only bitmap with no
    // ops->fill_rect of its own. Fall back to one pix_bitmap_set_pixel()
    // call at a time, which still routes through ops->set_pixel if that's
    // implemented - see pix_bitmap_ops_t's own doc.
    for (uint16_t dy = 0; dy < size.h; dy++) {
      for (uint16_t dx = 0; dx < size.w; dx++) {
        pix_point_t point = {
            .x = (int16_t)(origin.x + dx),
            .y = (int16_t)(origin.y + dy),
        };
        pix_bitmap_set_pixel(bitmap, point, color);
      }
    }
    return;
  }

  switch (bitmap->fmt) {
  case PIX_FMT_RGBA32:
    _pix_bitmap_rgba32_fill_rect(bitmap, origin, size, color);
    return;
  case PIX_FMT_RGB888:
    _pix_bitmap_rgb888_fill_rect(bitmap, origin, size, color);
    return;
  case PIX_FMT_RGB565:
    _pix_bitmap_rgb565_fill_rect(bitmap, origin, size, color);
    return;
  case PIX_FMT_MONO:
    _pix_bitmap_mono_fill_rect(bitmap, origin, size, color);
    return;
  case PIX_FMT_XRGB8888:
    _pix_bitmap_xrgb8888_fill_rect(bitmap, origin, size, color);
    return;
  }
}

void pix_bitmap_draw_line(pix_bitmap_t *bitmap, pix_point_t a, pix_point_t b,
                          pix_color_t color) {
  if (bitmap == NULL) {
    return;
  }
  if (bitmap->ops != NULL && bitmap->ops->draw_line != NULL) {
    bitmap->ops->draw_line(bitmap, a, b, color);
    return;
  }

  // Horizontal and vertical lines are each just a one-pixel-thick rect -
  // delegate to fill_rect() rather than re-deriving its memset()/blend
  // logic here. A single point (a == b) matches the horizontal case below
  // and draws correctly as a 1x1 fill.
  if (a.y == b.y) {
    int16_t x0 = a.x < b.x ? a.x : b.x;
    int16_t x1 = a.x < b.x ? b.x : a.x;
    pix_bitmap_fill_rect(bitmap, (pix_point_t){.x = x0, .y = a.y},
                         (pix_size_t){.w = (uint16_t)(x1 - x0 + 1), .h = 1},
                         color);
    return;
  }
  if (a.x == b.x) {
    int16_t y0 = a.y < b.y ? a.y : b.y;
    int16_t y1 = a.y < b.y ? b.y : a.y;
    pix_bitmap_fill_rect(bitmap, (pix_point_t){.x = a.x, .y = y0},
                         (pix_size_t){.w = 1, .h = (uint16_t)(y1 - y0 + 1)},
                         color);
    return;
  }

  _pix_bitmap_draw_line(bitmap, a, b, color);
}

void pix_bitmap_set_op(pix_bitmap_t *bitmap, pix_op_t op) {
  if (bitmap == NULL) {
    return;
  }
  bitmap->op = op;
}

void pix_bitmap_blit(pix_bitmap_t *dst, pix_point_t origin, const pix_bitmap_t *src,
                     pix_point_t src_origin, pix_size_t size) {
  if (dst == NULL || src == NULL) {
    return;
  }

  // Clipped to the source, then the destination
  int32_t dx = origin.x, dy = origin.y, sx = src_origin.x, sy = src_origin.y;
  int32_t w = size.w, h = size.h;
  if (!_pix_blit_clip(src->size, &sx, &sy, &dx, &dy, &w, &h) ||
      !_pix_blit_clip(dst->size, &dx, &dy, &sx, &sy, &w, &h)) {
    return;
  }

  if (dst->ops != NULL && dst->ops->blit != NULL &&
      dst->ops->blit(dst, (pix_point_t){.x = (int16_t)dx, .y = (int16_t)dy}, src,
                     (pix_point_t){.x = (int16_t)sx, .y = (int16_t)sy},
                     (pix_size_t){.w = (uint16_t)w, .h = (uint16_t)h})) {
    return;
  }
  if (_pix_blit_rows(dst, dx, dy, src, sx, sy, w, h)) {
    return;
  }

  // A pixel at a time, converted and composited as set_pixel() does, in the
  // order which is safe when one bitmap overlaps itself
  bool same = dst == src || (dst->data != NULL && dst->data == src->data);
  bool up = same && (dy > sy || (dy == sy && dx > sx));
  for (int32_t i = 0; i < h; i++) {
    int32_t r = up ? h - 1 - i : i;
    for (int32_t j = 0; j < w; j++) {
      int32_t c = up ? w - 1 - j : j;
      pix_color_t color =
          pix_bitmap_get_pixel(src, (pix_point_t){.x = (int16_t)(sx + c), .y = (int16_t)(sy + r)});
      pix_bitmap_set_pixel(dst, (pix_point_t){.x = (int16_t)(dx + c), .y = (int16_t)(dy + r)},
                           color);
    }
  }
}

void pix_bitmap_blit_mono(pix_bitmap_t *dst, pix_point_t origin, const pix_bitmap_t *src,
                          pix_point_t src_origin, pix_size_t size, pix_color_t color) {
  if (dst == NULL || src == NULL || src->fmt != PIX_FMT_MONO) {
    return;
  }
  if (color == PIX_COLOR_NONE) {
    pix_bitmap_blit(dst, origin, src, src_origin, size);
    return;
  }

  int32_t dx = origin.x, dy = origin.y, sx = src_origin.x, sy = src_origin.y;
  int32_t w = size.w, h = size.h;
  if (!_pix_blit_clip(src->size, &sx, &sy, &dx, &dy, &w, &h) ||
      !_pix_blit_clip(dst->size, &dx, &dy, &sx, &sy, &w, &h)) {
    return;
  }
  if (dst->ops != NULL && dst->ops->blit_mono != NULL &&
      dst->ops->blit_mono(dst, (pix_point_t){.x = (int16_t)dx, .y = (int16_t)dy}, src,
                          (pix_point_t){.x = (int16_t)sx, .y = (int16_t)sy},
                          (pix_size_t){.w = (uint16_t)w, .h = (uint16_t)h}, color)) {
    return;
  }

  // Each row's runs of set bits, a fill each, read a byte at a time where
  // there's memory, or a pixel at a time where there isn't
  const uint8_t *data = src->ops == NULL || src->ops->get_pixel == NULL ? src->data : NULL;
  for (int32_t r = 0; r < h; r++) {
    const uint8_t *line = data != NULL ? data + (size_t)(sy + r) * src->stride : NULL;
    int32_t run = -1;
    for (int32_t c = 0; c <= w; c++) {
      bool set = false;
      if (c < w) {
        int32_t bit = sx + c;
        set = line != NULL ? (line[bit / 8] & (0x80 >> (bit % 8))) != 0
                           : pix_bitmap_get_pixel(src, (pix_point_t){.x = (int16_t)bit,
                                                                     .y = (int16_t)(sy + r)}) ==
                                 PIX_COLOR_WHITE;
      }
      if (set && run < 0) {
        run = c;
      } else if (!set && run >= 0) {
        pix_bitmap_fill_rect(dst, (pix_point_t){.x = (int16_t)(dx + run), .y = (int16_t)(dy + r)},
                             (pix_size_t){.w = (uint16_t)(c - run), .h = 1}, color);
        run = -1;
      }
    }
  }
}

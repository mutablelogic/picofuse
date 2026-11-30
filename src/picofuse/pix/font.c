#include "private.h"
#include <picofuse/pix/font.h>

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

// The next code point in UTF-8 text, or U+FFFD for a byte which isn't, moving on
static uint32_t _pix_utf8(const char **text) {
  const uint8_t *s = (const uint8_t *)*text;
  uint32_t code;
  int more;
  if (s[0] < 0x80) {
    *text += 1;
    return s[0];
  } else if ((s[0] & 0xE0) == 0xC0) {
    code = s[0] & 0x1F;
    more = 1;
  } else if ((s[0] & 0xF0) == 0xE0) {
    code = s[0] & 0x0F;
    more = 2;
  } else if ((s[0] & 0xF8) == 0xF0) {
    code = s[0] & 0x07;
    more = 3;
  } else {
    *text += 1;
    return 0xFFFD;
  }
  for (int i = 1; i <= more; i++) {
    if ((s[i] & 0xC0) != 0x80) {
      *text += i; // up to what isn't a continuation, which may be the NUL
      return 0xFFFD;
    }
    code = (code << 6) | (s[i] & 0x3F);
  }
  *text += 1 + more;
  return code;
}

// A glyph's set pixels in a color: each row's runs of them as one fill, which
// on SDL is one draw call a run rather than a pixel
static void _pix_draw_glyph(pix_bitmap_t *bitmap, const pix_font_t *font,
                            const pix_glyph_t *glyph, int32_t x, int32_t y, pix_color_t color) {
  const pix_bitmap_t *src = font->bitmap;
  const uint8_t *data = src->data;
  for (int32_t row = 0; row < glyph->size.h; row++) {
    const uint8_t *line = data + (size_t)(glyph->origin.y + row) * src->stride;
    int32_t run = -1;
    for (int32_t col = 0; col <= glyph->size.w; col++) {
      int32_t bit = glyph->origin.x + col;
      bool set = col < glyph->size.w && (line[bit / 8] & (0x80 >> (bit % 8)));
      if (set && run < 0) {
        run = col;
      } else if (!set && run >= 0) {
        pix_bitmap_fill_rect(bitmap, (pix_point_t){.x = (int16_t)(x + run), .y = (int16_t)(y + row)},
                             (pix_size_t){.w = (uint16_t)(col - run), .h = 1}, color);
        run = -1;
      }
    }
  }
}

///////////////////////////////////////////////////////////////////////////////
// PUBLIC METHODS

const pix_glyph_t *pix_font_glyph(const pix_font_t *font, uint32_t code) {
  if (font == NULL) {
    return NULL;
  }
  for (int pass = 0; pass < 2; pass++) {
    size_t lo = 0, hi = font->count;
    while (lo < hi) {
      size_t mid = (lo + hi) / 2;
      if (font->glyphs[mid].code == code) {
        return &font->glyphs[mid];
      } else if (font->glyphs[mid].code < code) {
        lo = mid + 1;
      } else {
        hi = mid;
      }
    }
    if (code == font->missing) {
      break;
    }
    code = font->missing;
  }
  return NULL;
}

pix_size_t pix_font_measure(const pix_font_t *font, const char *text) {
  pix_size_t size = {0};
  if (font == NULL || text == NULL || *text == '\0') {
    return size;
  }
  int32_t width = 0, widest = 0, lines = 1;
  while (*text != '\0') {
    uint32_t code = _pix_utf8(&text);
    if (code == '\n') {
      lines++;
      width = 0;
      continue;
    }
    const pix_glyph_t *glyph = pix_font_glyph(font, code);
    width += glyph != NULL ? glyph->advance : 0;
    widest = width > widest ? width : widest;
  }
  size.w = (uint16_t)(widest > UINT16_MAX ? UINT16_MAX : widest);
  size.h = (uint16_t)(lines * font->height > UINT16_MAX ? UINT16_MAX : lines * font->height);
  return size;
}

pix_point_t pix_bitmap_draw_text(pix_bitmap_t *bitmap, const pix_font_t *font,
                                 pix_point_t origin, const char *text, pix_color_t color) {
  if (bitmap == NULL || font == NULL || font->bitmap == NULL ||
      font->bitmap->data == NULL || text == NULL) {
    return origin;
  }
  int32_t x = origin.x, y = origin.y;
  while (*text != '\0') {
    uint32_t code = _pix_utf8(&text);
    if (code == '\n') {
      x = origin.x;
      y += font->height;
      continue;
    }
    const pix_glyph_t *glyph = pix_font_glyph(font, code);
    if (glyph == NULL) {
      continue;
    }
    // Only what's on the bitmap
    if (x + glyph->x < bitmap->size.w && y + glyph->y < bitmap->size.h &&
        x + glyph->x + glyph->size.w > 0 && y + glyph->y + glyph->size.h > 0) {
      _pix_draw_glyph(bitmap, font, glyph, x + glyph->x, y + glyph->y, color);
    }
    x += glyph->advance;
  }
  return (pix_point_t){.x = (int16_t)x, .y = (int16_t)y};
}

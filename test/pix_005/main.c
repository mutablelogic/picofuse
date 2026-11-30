#include <picofuse/pix.h>
#include <picofuse/sys.h>
#include <string.h>
#include <test/test.h>

// Fonts, with Spleen 8x16: a code's glyph, and '?' for one it hasn't; the size
// text takes, by lines, and in UTF-8; drawing "A", pixel for pixel as the glyph's
// bits, in a color over what's there; "é" drawn as '?'; text clipped at each edge
// of the bitmap; and where the pen ends.

#define W 40
#define H 40

static uint8_t _data[H][W * 2];

static pix_bitmap_t _bitmap(void) {
  memset(_data, 0, sizeof(_data));
  pix_bitmap_t bitmap = {
      .data = _data, .size = {.w = W, .h = H}, .stride = W * 2, .fmt = PIX_FMT_RGB565, .op = PIX_SET};
  pix_bitmap_fill_rect(&bitmap, (pix_point_t){0}, bitmap.size, PIX_COLOR_BLUE);
  return bitmap;
}

// Whether a glyph's pixel is set, in its font's bitmap
static bool _bit(const pix_font_t *font, const pix_glyph_t *glyph, int x, int y) {
  return pix_bitmap_get_pixel(font->bitmap, (pix_point_t){.x = (int16_t)(glyph->origin.x + x),
                                                          .y = (int16_t)(glyph->origin.y + y)}) ==
         PIX_COLOR_WHITE;
}

// The bitmap at (ox, oy) on is the glyph: its set pixels red, the rest blue
static void _check_glyph(const pix_bitmap_t *bitmap, const pix_font_t *font,
                         const pix_glyph_t *glyph, int ox, int oy) {
  int set = 0;
  for (int y = 0; y < glyph->size.h; y++) {
    for (int x = 0; x < glyph->size.w; x++) {
      pix_point_t p = {.x = (int16_t)(ox + glyph->x + x), .y = (int16_t)(oy + glyph->y + y)};
      if (p.x < 0 || p.y < 0 || p.x >= W || p.y >= H) {
        continue;
      }
      pix_color_t got = pix_bitmap_get_pixel(bitmap, p);
      bool want = _bit(font, glyph, x, y);
      set += want;
      test_assert(want ? pix_color_r(got) > 0xF0 && pix_color_b(got) < 0x10
                       : pix_color_b(got) > 0xF0 && pix_color_r(got) < 0x10);
    }
  }
  (void)set;
}

test_main_sys(0) {
  const pix_font_t *font = &pix_font_spleen_8x16;
  test_assert(font->count == 95 && font->height == 16 && font->ascent == 12);

  // Glyphs: each of ASCII's, in order, and '?' for any other
  const pix_glyph_t *a = pix_font_glyph(font, 'A');
  test_assert(a != NULL && a->code == 'A' && a->advance == 8 && a->size.w == 8 && a->size.h == 16);
  test_assert(pix_font_glyph(font, ' ')->code == ' ' && pix_font_glyph(font, '~')->code == '~');
  test_assert(pix_font_glyph(font, 0xE9)->code == '?'); // é
  test_assert(pix_font_glyph(font, 0x1F600)->code == '?');
  test_assert(pix_font_glyph(NULL, 'A') == NULL);
  for (size_t i = 1; i < font->count; i++) {
    test_assert(font->glyphs[i - 1].code < font->glyphs[i].code);
  }

  // Sizes: by the widest line, and lines
  pix_size_t size = pix_font_measure(font, "Hi");
  test_assert(size.w == 16 && size.h == 16);
  size = pix_font_measure(font, "a\nbcd\n");
  test_assert(size.w == 24 && size.h == 48);
  size = pix_font_measure(font, "caf\xc3\xa9"); // café: é is one glyph, '?'
  test_assert(size.w == 32 && size.h == 16);
  size = pix_font_measure(font, "");
  test_assert(size.w == 0 && size.h == 0);
  size = pix_font_measure(font, "\xff\xc3"); // not UTF-8: each a '?'
  test_assert(size.w == 16);

  // "A", red over blue, as its bits; the pen moves on by its advance
  pix_bitmap_t bitmap = _bitmap();
  pix_point_t pen = pix_bitmap_draw_text(&bitmap, font, (pix_point_t){.x = 5, .y = 3}, "A", PIX_COLOR_RED);
  test_assert(pen.x == 13 && pen.y == 3);
  _check_glyph(&bitmap, font, a, 5, 3);
  test_assert(pix_bitmap_get_pixel(&bitmap, (pix_point_t){.x = 4, .y = 3}) ==
              pix_bitmap_get_pixel(&bitmap, (pix_point_t){.x = 30, .y = 30})); // around it, blue

  // é as '?', and a second line at the left
  bitmap = _bitmap();
  pen = pix_bitmap_draw_text(&bitmap, font, (pix_point_t){.x = 2, .y = 0}, "x\n\xc3\xa9", PIX_COLOR_RED);
  test_assert(pen.x == 10 && pen.y == 16);
  _check_glyph(&bitmap, font, pix_font_glyph(font, 'x'), 2, 0);
  _check_glyph(&bitmap, font, pix_font_glyph(font, '?'), 2, 16);

  // Clipped at each edge, and wholly outside
  static const pix_point_t clips[] = {{-4, 10}, {35, 10}, {10, -9}, {10, 33}, {100, 100}, {-50, 0}};
  for (size_t i = 0; i < sizeof(clips) / sizeof(clips[0]); i++) {
    bitmap = _bitmap();
    pix_bitmap_draw_text(&bitmap, font, clips[i], "M", PIX_COLOR_RED);
    _check_glyph(&bitmap, font, pix_font_glyph(font, 'M'), clips[i].x, clips[i].y);
  }
  sys_printf("[pix_005] Spleen 8x16: %u glyphs, drawn and measured\n", (unsigned)font->count);
}

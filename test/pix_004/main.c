#include <picofuse/pix.h>
#include <picofuse/sys.h>
#include <string.h>
#include <test/test.h>

// pix_bitmap_blit(): from every format into every other, a rectangle clipped at
// each edge of either bitmap, scrolling one bitmap within itself both ways, a
// half-transparent pixel blended over each format, and MONO by whole bytes and
// not; and pix_bitmap_blit_mono() onto every format.

#define W 16
#define H 8
#define STRIDE (W * 4 + 4) // wider than any row, as a display's can be

static const pix_format_t _formats[] = {PIX_FMT_RGBA32, PIX_FMT_RGB888, PIX_FMT_RGB565,
                                        PIX_FMT_XRGB8888, PIX_FMT_MONO};
#define FORMATS (sizeof(_formats) / sizeof(_formats[0]))

static uint8_t _data[3][H][STRIDE];

static pix_bitmap_t _bitmap(int i, pix_format_t fmt, pix_op_t op) {
  memset(_data[i], 0, sizeof(_data[i]));
  return (pix_bitmap_t){
      .data = _data[i], .size = {.w = W, .h = H}, .stride = STRIDE, .fmt = fmt, .op = op};
}

// A color as a format keeps it: set and read back from a one-pixel bitmap
static pix_color_t _as(pix_format_t fmt, pix_color_t color) {
  uint8_t data[4] = {0};
  pix_bitmap_t one = {.data = data, .size = {.w = 1, .h = 1}, .stride = 4, .fmt = fmt, .op = PIX_SET};
  pix_bitmap_set_pixel(&one, (pix_point_t){0}, color);
  return pix_bitmap_get_pixel(&one, (pix_point_t){0});
}

// A different color at each pixel, which survives any format: black or white
// in a checkerboard, with a little red and green where there's room
static pix_color_t _pattern(int x, int y) {
  return ((x + y) % 2) ? PIX_COLOR_RGBA(0xFF, (uint8_t)(x * 16), (uint8_t)(y * 32), 0xFF)
                       : PIX_COLOR_RGBA(0x00, (uint8_t)(y * 16), (uint8_t)(x * 8), 0xFF);
}

static void _fill(pix_bitmap_t *bitmap) {
  for (int y = 0; y < H; y++) {
    for (int x = 0; x < W; x++) {
      pix_bitmap_set_pixel(bitmap, (pix_point_t){.x = (int16_t)x, .y = (int16_t)y}, _pattern(x, y));
    }
  }
}

static pix_color_t _get(const pix_bitmap_t *bitmap, int x, int y) {
  return pix_bitmap_get_pixel(bitmap, (pix_point_t){.x = (int16_t)x, .y = (int16_t)y});
}

// Every pixel of dst: inside the rectangle at (dx, dy), what src has at (sx, sy)
// on, as dst's format keeps it; outside, what was there
static void _check(const pix_bitmap_t *dst, const pix_bitmap_t *before, const pix_bitmap_t *src,
                   int dx, int dy, int sx, int sy, int w, int h) {
  for (int y = 0; y < H; y++) {
    for (int x = 0; x < W; x++) {
      bool in = x >= dx && x < dx + w && y >= dy && y < dy + h;
      pix_color_t want = in ? _as(dst->fmt, _get(src, sx + x - dx, sy + y - dy)) : _get(before, x, y);
      if (_get(dst, x, y) != want) {
        sys_printf("[pix_004] %d->%d at %d,%d: %08x, not %08x\n", (int)src->fmt, (int)dst->fmt, x, y,
                   (unsigned)_get(dst, x, y), (unsigned)want);
        test_assert(false);
      }
    }
  }
}

test_main_sys(0) {
  // Every format into every other, a rectangle inside both
  for (size_t i = 0; i < FORMATS; i++) {
    for (size_t j = 0; j < FORMATS; j++) {
      pix_bitmap_t src = _bitmap(0, _formats[i], PIX_SET);
      pix_bitmap_t dst = _bitmap(1, _formats[j], PIX_SET);
      pix_bitmap_t before = _bitmap(2, _formats[j], PIX_SET);
      _fill(&src);
      pix_bitmap_fill_rect(&dst, (pix_point_t){0}, dst.size, PIX_COLOR_BLUE);
      pix_bitmap_fill_rect(&before, (pix_point_t){0}, before.size, PIX_COLOR_BLUE);
      pix_bitmap_blit(&dst, (pix_point_t){.x = 3, .y = 2}, &src, (pix_point_t){.x = 5, .y = 1},
                      (pix_size_t){.w = 9, .h = 4});
      _check(&dst, &before, &src, 3, 2, 5, 1, 9, 4);
    }
  }
  sys_printf("[pix_004] %u formats into each other\n", (unsigned)FORMATS);

  // Clipped at each edge: of the destination, and of the source
  static const struct {
    int dx, dy, sx, sy, w, h;     // asked for
    int cdx, cdy, csx, csy, cw, ch; // what's copied
  } clips[] = {
      {-3, 1, 0, 0, 8, 4, 0, 1, 3, 0, 5, 4},       // off the destination's left
      {12, -2, 0, 0, 8, 6, 12, 0, 0, 2, 4, 4},     // off its right and top
      {2, 5, 0, 0, 6, 9, 2, 5, 0, 0, 6, 3},        // off its bottom
      {1, 1, -4, -1, 8, 5, 5, 2, 0, 0, 4, 4},      // off the source's left and top
      {0, 0, 12, 6, 8, 8, 0, 0, 12, 6, 4, 2},      // off its right and bottom
      {20, 0, 0, 0, 4, 4, 0, 0, 0, 0, 0, 0},       // all outside
  };
  for (size_t c = 0; c < sizeof(clips) / sizeof(clips[0]); c++) {
    pix_bitmap_t src = _bitmap(0, PIX_FMT_RGB565, PIX_SET);
    pix_bitmap_t dst = _bitmap(1, PIX_FMT_RGBA32, PIX_SET);
    pix_bitmap_t before = _bitmap(2, PIX_FMT_RGBA32, PIX_SET);
    _fill(&src);
    pix_bitmap_blit(&dst, (pix_point_t){.x = (int16_t)clips[c].dx, .y = (int16_t)clips[c].dy}, &src,
                    (pix_point_t){.x = (int16_t)clips[c].sx, .y = (int16_t)clips[c].sy},
                    (pix_size_t){.w = (uint16_t)clips[c].w, .h = (uint16_t)clips[c].h});
    _check(&dst, &before, &src, clips[c].cdx, clips[c].cdy, clips[c].csx, clips[c].csy,
           clips[c].cw, clips[c].ch);
  }
  sys_printf("[pix_004] clipped at each edge\n");

  // Scrolled within itself, down and right, then up and left, in each format:
  // as a copy of it made first
  for (size_t i = 0; i < FORMATS; i++) {
    for (int way = 0; way < 2; way++) {
      pix_bitmap_t bitmap = _bitmap(0, _formats[i], PIX_SET);
      pix_bitmap_t copy = _bitmap(2, _formats[i], PIX_SET);
      _fill(&bitmap);
      pix_bitmap_blit(&copy, (pix_point_t){0}, &bitmap, (pix_point_t){0}, bitmap.size);
      int sx = way == 0 ? 0 : 8, sy = way == 0 ? 0 : 2, dx = way == 0 ? 8 : 0, dy = way == 0 ? 2 : 0;
      pix_bitmap_blit(&bitmap, (pix_point_t){.x = (int16_t)dx, .y = (int16_t)dy}, &bitmap,
                      (pix_point_t){.x = (int16_t)sx, .y = (int16_t)sy}, (pix_size_t){.w = 8, .h = 6});
      _check(&bitmap, &copy, &copy, dx, dy, sx, sy, 8, 6);
      // by one pixel too, where every pixel overlaps the next
      _fill(&bitmap);
      pix_bitmap_blit(&copy, (pix_point_t){0}, &bitmap, (pix_point_t){0}, bitmap.size);
      pix_bitmap_blit(&bitmap, (pix_point_t){.x = (int16_t)(way == 0 ? 1 : 0), .y = 0}, &bitmap,
                      (pix_point_t){.x = (int16_t)(way == 0 ? 0 : 1), .y = 0}, (pix_size_t){.w = W - 1, .h = H});
      _check(&bitmap, &copy, &copy, way == 0 ? 1 : 0, 0, way == 0 ? 0 : 1, 0, W - 1, H);
    }
  }
  sys_printf("[pix_004] scrolled within itself\n");

  // A half-transparent pixel blended over each format, as set_pixel() blends it;
  // and copied, alpha and all, with PIX_SET
  const pix_color_t half = PIX_COLOR_RGBA(0xFF, 0x00, 0x00, 0x80);
  for (size_t j = 0; j < FORMATS; j++) {
    pix_bitmap_t src = _bitmap(0, PIX_FMT_RGBA32, PIX_SET);
    pix_bitmap_set_pixel(&src, (pix_point_t){0}, half);
    pix_bitmap_t dst = _bitmap(1, _formats[j], PIX_BLEND);
    pix_bitmap_t want = _bitmap(2, _formats[j], PIX_BLEND);
    pix_bitmap_fill_rect(&dst, (pix_point_t){0}, dst.size, PIX_COLOR_BLUE);
    pix_bitmap_fill_rect(&want, (pix_point_t){0}, want.size, PIX_COLOR_BLUE);
    pix_bitmap_set_pixel(&want, (pix_point_t){.x = 2, .y = 3}, half);
    pix_bitmap_blit(&dst, (pix_point_t){.x = 2, .y = 3}, &src, (pix_point_t){0}, (pix_size_t){.w = 1, .h = 1});
    test_assert(_get(&dst, 2, 3) == _get(&want, 2, 3));
    test_assert(_get(&dst, 2, 3) != _as(_formats[j], PIX_COLOR_BLUE) || _formats[j] == PIX_FMT_MONO);
  }
  {
    pix_bitmap_t src = _bitmap(0, PIX_FMT_RGBA32, PIX_SET);
    pix_bitmap_set_pixel(&src, (pix_point_t){0}, half);
    pix_bitmap_t dst = _bitmap(1, PIX_FMT_RGBA32, PIX_SET);
    pix_bitmap_blit(&dst, (pix_point_t){0}, &src, (pix_point_t){0}, (pix_size_t){.w = 1, .h = 1});
    test_assert(_get(&dst, 0, 0) == half);
  }
  sys_printf("[pix_004] blended\n");

  // MONO, by whole bytes, and at an odd column
  for (int odd = 0; odd < 2; odd++) {
    pix_bitmap_t src = _bitmap(0, PIX_FMT_MONO, PIX_SET);
    pix_bitmap_t dst = _bitmap(1, PIX_FMT_MONO, PIX_SET);
    pix_bitmap_t before = _bitmap(2, PIX_FMT_MONO, PIX_SET);
    _fill(&src);
    int dx = odd ? 3 : 8, sx = odd ? 5 : 0, w = odd ? 7 : 8;
    pix_bitmap_blit(&dst, (pix_point_t){.x = (int16_t)dx, .y = 1}, &src, (pix_point_t){.x = (int16_t)sx, .y = 0},
                    (pix_size_t){.w = (uint16_t)w, .h = 5});
    _check(&dst, &before, &src, dx, 1, sx, 0, w, 5);
  }
  sys_printf("[pix_004] MONO\n");

  // pix_bitmap_blit_mono(): a MONO source's set bits in a color, clipped at
  // the left and bottom, onto every format by either op, opaque and half
  // transparent - as set_pixel() for each set bit would, and the rest untouched
  static const pix_color_t colors[] = {PIX_COLOR_RGBA(0x20, 0x80, 0xE0, 0xFF),
                                       PIX_COLOR_RGBA(0xE0, 0x40, 0x10, 0x80)};
  for (size_t j = 0; j < FORMATS; j++) {
    for (int op = PIX_SET; op <= PIX_BLEND; op++) {
      for (size_t c = 0; c < 2; c++) {
        pix_bitmap_t src = _bitmap(0, PIX_FMT_MONO, PIX_SET);
        pix_bitmap_t dst = _bitmap(1, _formats[j], (pix_op_t)op);
        pix_bitmap_t want = _bitmap(2, _formats[j], (pix_op_t)op);
        for (int y = 0; y < H; y++) {
          for (int x = 0; x < W; x++) { // runs of set bits up to 4 long
            pix_bitmap_set_pixel(&src, (pix_point_t){.x = (int16_t)x, .y = (int16_t)y},
                                 (x * 3 + y * 5) % 7 < 4 ? PIX_COLOR_WHITE : PIX_COLOR_BLACK);
          }
        }
        _fill(&dst);
        _fill(&want);
        int dx = -2, dy = 3, sx = 3, sy = 1, w = 9, h = 7;
        for (int y = 0; y < h; y++) {
          for (int x = 0; x < w; x++) {
            int tx = dx + x, ty = dy + y;
            if (tx >= 0 && ty < H &&
                _get(&src, sx + x, sy + y) == PIX_COLOR_WHITE) {
              pix_bitmap_set_pixel(&want, (pix_point_t){.x = (int16_t)tx, .y = (int16_t)ty},
                                   colors[c]);
            }
          }
        }
        pix_bitmap_blit_mono(&dst, (pix_point_t){.x = (int16_t)dx, .y = (int16_t)dy}, &src,
                             (pix_point_t){.x = (int16_t)sx, .y = (int16_t)sy},
                             (pix_size_t){.w = (uint16_t)w, .h = (uint16_t)h}, colors[c]);
        for (int y = 0; y < H; y++) {
          for (int x = 0; x < W; x++) {
            test_assert(_get(&dst, x, y) == _get(&want, x, y));
          }
        }
      }
    }
  }
  sys_printf("[pix_004] blit_mono\n");

  // PIX_COLOR_NONE is a color like any other: nothing blended, and set bits
  // made transparent black by PIX_SET, with clear bits left; and a source that
  // isn't MONO draws nothing
  {
    pix_bitmap_t src = _bitmap(0, PIX_FMT_MONO, PIX_SET);
    _fill(&src);
    for (int op = PIX_SET; op <= PIX_BLEND; op++) {
      pix_bitmap_t dst = _bitmap(1, PIX_FMT_RGBA32, (pix_op_t)op);
      pix_bitmap_t before = _bitmap(2, PIX_FMT_RGBA32, (pix_op_t)op);
      _fill(&dst);
      _fill(&before);
      pix_bitmap_blit_mono(&dst, (pix_point_t){.x = 1, .y = 1}, &src,
                           (pix_point_t){.x = 2, .y = 0}, (pix_size_t){.w = 9, .h = 5},
                           PIX_COLOR_NONE);
      for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) {
          bool in = x >= 1 && x < 10 && y >= 1 && y < 6;
          bool set = in && _get(&src, x + 1, y - 1) == PIX_COLOR_WHITE;
          pix_color_t want = op == PIX_SET && set ? PIX_COLOR_NONE : _get(&before, x, y);
          test_assert(_get(&dst, x, y) == want);
        }
      }
    }

    pix_bitmap_t dst = _bitmap(1, PIX_FMT_RGB565, PIX_SET);

    pix_bitmap_t rgb = _bitmap(0, PIX_FMT_RGBA32, PIX_SET);
    _fill(&rgb);
    memcpy(_data[2], _data[1], sizeof(_data[1]));
    pix_bitmap_blit_mono(&dst, (pix_point_t){0}, &rgb, (pix_point_t){0}, rgb.size,
                         PIX_COLOR_RED);
    test_assert(memcmp(_data[1], _data[2], sizeof(_data[1])) == 0);
    pix_bitmap_blit_mono(NULL, (pix_point_t){0}, &src, (pix_point_t){0}, src.size, PIX_COLOR_RED);
  }
  sys_printf("[pix_004] blit_mono none\n");

  // Nothing, for a NULL either side
  pix_bitmap_t src = _bitmap(0, PIX_FMT_RGBA32, PIX_SET);
  pix_bitmap_blit(NULL, (pix_point_t){0}, &src, (pix_point_t){0}, src.size);
  pix_bitmap_blit(&src, (pix_point_t){0}, NULL, (pix_point_t){0}, src.size);
}

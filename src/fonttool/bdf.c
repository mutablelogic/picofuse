#include "fonttool.h"
#include <stdlib.h>
#include <string.h>

// BDF, the X11 bitmap font format: a header with properties, including
// FONT_ASCENT and FONT_DESCENT, then each glyph's ENCODING, DWIDTH (its
// advance), BBX (its bitmap's size, and its offset from the pen on the
// baseline) and BITMAP, a row of hex bytes a line

static bool _fail(const char *path, int line, const char *message) {
  fprintf(stderr, "fonttool: %s:%d: %s\n", path, line, message);
  return false;
}

bool fonttool_read_bdf(FILE *f, const char *path, const fonttool_ranges_t *ranges,
                       fonttool_font_t *font) {
  char buf[512];
  int line = 0, ascent = -1, descent = -1;
  fonttool_glyph_t glyph;
  bool in_glyph = false, in_bitmap = false;
  int row = 0;
  size_t comment = 0;

  font->glyphs = calloc(FONTTOOL_MAX_GLYPHS, sizeof(fonttool_glyph_t));
  font->count = 0;
  font->comment[0] = '\0';
  if (font->glyphs == NULL) {
    return _fail(path, 0, "out of memory");
  }

  while (fgets(buf, sizeof(buf), f) != NULL) {
    line++;
    buf[strcspn(buf, "\r\n")] = '\0';
    if (in_bitmap) {
      if (strcmp(buf, "ENDCHAR") == 0) {
        in_bitmap = in_glyph = false;
        if (row != glyph.h) {
          return _fail(path, line, "a glyph's bitmap has the wrong number of rows");
        }
        // Its top, from the top of a line: the baseline's at the ascent, and its
        // bitmap's bottom is y above it
        glyph.y = ascent - (glyph.y + glyph.h);
        if (fonttool_ranges_has(ranges, glyph.code)) {
          if (font->count == FONTTOOL_MAX_GLYPHS) {
            return _fail(path, line, "too many glyphs");
          }
          font->glyphs[font->count++] = glyph;
        }
        continue;
      }
      if (row >= glyph.h || row >= FONTTOOL_MAX_SIZE) {
        return _fail(path, line, "a glyph's bitmap has too many rows");
      }
      // Its bytes, left to right, into the top of the row
      uint64_t bits = 0;
      size_t n = strlen(buf);
      if (n == 0 || n > 16 || n % 2 != 0) {
        return _fail(path, line, "a bitmap row isn't whole bytes of hex");
      }
      bits = strtoull(buf, NULL, 16);
      glyph.rows[row++] = bits << (64 - 4 * n);
      continue;
    }

    if (strncmp(buf, "COMMENT", 7) == 0 && !in_glyph) {
      const char *text = buf[7] == ' ' ? buf + 8 : buf + 7;
      size_t n = strlen(text);
      if (comment + n + 2 < sizeof(font->comment)) {
        memcpy(font->comment + comment, text, n);
        comment += n;
        font->comment[comment++] = '\n';
        font->comment[comment] = '\0';
      }
    } else if (sscanf(buf, "FONT_ASCENT %d", &ascent) == 1 ||
               sscanf(buf, "FONT_DESCENT %d", &descent) == 1) {
      continue;
    } else if (strncmp(buf, "STARTCHAR", 9) == 0) {
      if (ascent < 0 || descent < 0) {
        return _fail(path, line, "no FONT_ASCENT and FONT_DESCENT before the glyphs");
      }
      memset(&glyph, 0, sizeof(glyph));
      glyph.code = UINT32_MAX;
      in_glyph = true;
    } else if (in_glyph && strncmp(buf, "ENCODING", 8) == 0) {
      long code = strtol(buf + 8, NULL, 10);
      glyph.code = code < 0 ? UINT32_MAX : (uint32_t)code;
    } else if (in_glyph && strncmp(buf, "DWIDTH", 6) == 0) {
      glyph.advance = (int)strtol(buf + 6, NULL, 10);
    } else if (in_glyph && strncmp(buf, "BBX", 3) == 0) {
      // BBX's y is from the baseline to the bitmap's bottom, which ENDCHAR turns
      // into a top from the line's top
      if (sscanf(buf, "BBX %d %d %d %d", &glyph.w, &glyph.h, &glyph.x, &glyph.y) != 4 ||
          glyph.w < 0 || glyph.w > FONTTOOL_MAX_SIZE || glyph.h < 0 ||
          glyph.h > FONTTOOL_MAX_SIZE) {
        return _fail(path, line, "a glyph's BBX won't do");
      }
    } else if (in_glyph && strcmp(buf, "BITMAP") == 0) {
      in_bitmap = true;
      row = 0;
    }
  }
  if (ascent < 0 || descent < 0) {
    return _fail(path, line, "no FONT_ASCENT and FONT_DESCENT");
  }
  font->ascent = ascent;
  font->height = ascent + descent;
  return true;
}

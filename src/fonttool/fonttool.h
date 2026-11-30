#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

// A font as fonttool reads it, from any format: its glyphs, each a bitmap of
// bits, one row after another, and where it sits on a line

#define FONTTOOL_MAX_GLYPHS 65536
#define FONTTOOL_MAX_SIZE 64   // the widest or tallest glyph, in pixels
#define FONTTOOL_MAX_COMMENT 4096

typedef struct {
  uint32_t code;    // Unicode code point
  int w, h;         // its bitmap's size
  int x, y;         // its bitmap's top left, from the pen at the top of a line
  int advance;      // how far the pen moves on
  uint64_t rows[FONTTOOL_MAX_SIZE]; // a row's bits, the leftmost in bit 63
} fonttool_glyph_t;

typedef struct {
  int height;       // a line's height
  int ascent;       // the baseline, from the top of a line
  char comment[FONTTOOL_MAX_COMMENT]; // the font's own, such as its copyright
  fonttool_glyph_t *glyphs;
  int count;
} fonttool_font_t;

// Which codes are read: ranges, inclusive
typedef struct {
  uint32_t from[32], to[32];
  int count;
} fonttool_ranges_t;

bool fonttool_ranges_has(const fonttool_ranges_t *ranges, uint32_t code);

// Readers, one a format: false, with a message on stderr, if it won't read
bool fonttool_read_bdf(FILE *f, const char *path, const fonttool_ranges_t *ranges,
                       fonttool_font_t *font);

// The C for a font, as a pix_font_t called pix_font_<name>
bool fonttool_write_c(FILE *f, const fonttool_font_t *font, const char *name,
                      const char *source);

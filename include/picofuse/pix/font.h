/**
 * @file font.h
 * @brief Bitmap fonts, and drawing text with them.
 * @defgroup PixelFont Font
 * @ingroup Pixel
 *
 * A font is a PIX_FMT_MONO bitmap of its glyphs, and a table of where each is
 * and how it sits on a line. Fonts are C, made from font files by picofuse's
 * fonttool, and const, so a Pico reads them from flash. A program has only the
 * fonts it uses.
 *
 * \code
 * pix_bitmap_draw_text(bitmap, &pix_font_spleen_8x16, (pix_point_t){.x = 4, .y = 4},
 *                      "Hello", PIX_COLOR_WHITE);
 * \endcode
 */
#pragma once
#include "bitmap.h"
#include "color.h"
#include "types.h"
#include <stddef.h>
#include <stdint.h>

/**
 * @brief A glyph: where it is in its font's bitmap, and how it sits on a line.
 * @ingroup PixelFont
 */
typedef struct {
  uint32_t code;      ///< Its Unicode code point.
  pix_point_t origin; ///< Its top left in the font's bitmap.
  pix_size_t size;    ///< Its size there.
  int8_t x;           ///< Its left, from the pen.
  int8_t y;           ///< Its top, from the top of the line.
  uint8_t advance;    ///< How far the pen moves on.
} pix_glyph_t;

/**
 * @brief A bitmap font.
 * @ingroup PixelFont
 */
typedef struct {
  const pix_bitmap_t *bitmap; ///< Every glyph, in one PIX_FMT_MONO bitmap.
  const pix_glyph_t *glyphs;  ///< Its glyphs, sorted by code.
  size_t count;               ///< How many.
  uint8_t height;             ///< A line's height.
  uint8_t ascent;             ///< The baseline, from the top of a line.
  uint32_t missing;           ///< The code drawn for one it hasn't, such as '?'.
} pix_font_t;

/** @brief Spleen 8x16, ASCII. Copyright Frederic Cambus, BSD-2-Clause. */
extern const pix_font_t pix_font_spleen_8x16;

/**
 * @brief A code's glyph, or the font's missing one's, or NULL.
 * @ingroup PixelFont
 */
const pix_glyph_t *pix_font_glyph(const pix_font_t *font, uint32_t code);

/**
 * @brief The size UTF-8 text takes: its widest line, and its lines' height.
 * @ingroup PixelFont
 * @param font The font. A size of zero if it's NULL.
 * @param text The text, where "\n" starts a line, or NULL.
 */
pix_size_t pix_font_measure(const pix_font_t *font, const char *text);

/**
 * @brief Draw UTF-8 text, a glyph's set pixels in a color.
 * @ingroup PixelFont
 * @param bitmap The bitmap drawn on, as its mode composites, and clipped to it.
 * @param font The font.
 * @param origin The top left of its first line.
 * @param text The text, where "\n" starts a line, at origin's left.
 * @param color The color, as pix_bitmap_blit_mono() draws it, a glyph at a
 * time: `PIX_COLOR_NONE` copies each glyph's box as black and white.
 * @return Where the pen ends: the top left of what would be drawn next.
 *
 * A code the font hasn't is drawn as its missing one, as is a byte which isn't
 * UTF-8.
 */
pix_point_t pix_bitmap_draw_text(pix_bitmap_t *bitmap, const pix_font_t *font,
                                 pix_point_t origin, const char *text, pix_color_t color);

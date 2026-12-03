/**
 * @file types.h
 * @brief Common pixel types and structures.
 * @ingroup Pixel
 *
 * Shared type definitions used across the pixel library.
 */
#pragma once
#include "color.h"
#include <stdbool.h>
#include <stdint.h>

/**
 * @brief Point structure representing X,Y coordinates.
 * @ingroup Pixel
 */
typedef struct {
  int16_t x; ///< X coordinate
  int16_t y; ///< Y coordinate
} pix_point_t;

/**
 * @brief Size structure representing width and height dimensions.
 * @ingroup Pixel
 */
typedef struct {
  uint16_t w; ///< Width in pixels
  uint16_t h; ///< Height in pixels
} pix_size_t;

/**
 * @brief Pixel format enumeration defining color depth and layout.
 * @ingroup Pixel
 */
typedef enum {
  PIX_FMT_RGBA32, ///< 32-bit RGBA format with alpha channel
  PIX_FMT_RGB888, ///< 24-bit RGB format without alpha channel
  PIX_FMT_RGB565, ///< 16-bit RGB format without alpha channel
  PIX_FMT_XRGB8888, ///< 32-bit, as Linux DRM's XRGB8888: the bytes are blue,
                    ///< green, red and one which is unused, without alpha
  PIX_FMT_MONO,   ///< 1 bit a pixel, row by row, the leftmost pixel in a byte's
                  ///< most significant bit, and 1 white: a color is white if
                  ///< it's at least half as bright as white
  PIX_FMT_GRAY4,  ///< 4 bits a pixel, row by row, the leftmost pixel in a
                  ///< byte's high nibble, 0 black and 15 white: a color's gray
                  ///< is the nearest of sixteen to its brightness, weighted as
                  ///< PIX_FMT_MONO's
} pix_format_t;

/**
 * @brief Compositing mode for drawing operations.
 * @ingroup Pixel
 */
typedef enum {
  PIX_SET,   ///< Overwrite the destination outright with the drawn color as
             ///< given, alpha channel included - no compositing against the
             ///< destination's previous color.
  PIX_BLEND, ///< Alpha-composite the drawn color over the destination's
             ///< existing color ("src over dst") - see @ref pix_color_blend.
} pix_op_t;


/**
 * @file jpeg.h
 * @brief JPEG images, decoded from a stream into a bitmap.
 * @defgroup PixelJPEG JPEG
 * @ingroup Pixel
 *
 * A JPEG image, read from a stream (see sys/io.h), such as a file on a volume
 * (see fs/file.h), and drawn into a bitmap, without the heap: a decoder's
 * from a small fixed pool, of @ref PIX_JPEG_CAPACITY, with its work area, and
 * the image is decoded a few pixels at a time, so it's never all in memory.
 * It can be drawn at its size, or at 1/2, 1/4 or 1/8 of it, which a large
 * photo needs to fit a small display.
 *
 * Baseline JPEGs are read, in color or grayscale, as cameras and phones
 * make them; progressive ones aren't. The decoder is ChaN's TJpgDec
 * (third_party/tjpgd).
 *
 * @code
 * sys_iostream_t *file = fs_file_open(volume, "/photo.jpg", sys_iostream_event_read);
 * pix_jpeg_t *jpeg = pix_jpeg_init(file);
 * if (jpeg != NULL) {
 *   uint8_t scale = pix_jpeg_scale_to_fit(jpeg, bitmap->size);
 *   pix_jpeg_draw(jpeg, bitmap, (pix_point_t){0, 0}, scale);
 *   pix_jpeg_deinit(jpeg);
 * }
 * sys_iostream_close(file);
 * @endcode
 */
#pragma once
#include "bitmap.h"
#include "types.h"
#include <picofuse/sys/io.h>
#include <stdbool.h>
#include <stdint.h>

///////////////////////////////////////////////////////////////////////////////
// CONSTANTS

/**
 * @brief How many images can be decoded at once.
 * @ingroup PixelJPEG
 *
 * Each decoder takes a fixed amount of memory, not the heap: about 4.2 KB.
 * Override by defining `PIX_JPEG_CAPACITY` at compile time.
 */
#ifndef PIX_JPEG_CAPACITY
#define PIX_JPEG_CAPACITY 1u
#endif

/**
 * @brief The largest scale, which draws an image at 1/8 of its size.
 * @ingroup PixelJPEG
 */
#define PIX_JPEG_SCALE_MAX 3u

///////////////////////////////////////////////////////////////////////////////
// TYPES

/**
 * @brief A JPEG image being decoded - opaque.
 * @ingroup PixelJPEG
 */
typedef struct pix_jpeg_t pix_jpeg_t;

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

/** @name Lifecycle
 * @{ */

/**
 * @brief Read a JPEG image's header from a stream.
 * @ingroup PixelJPEG
 * @param stream The stream, which is read from where it is, and stays the
 * caller's, to close after the image is released.
 * @return The image, or `NULL` if the stream's `NULL`, it isn't a JPEG which
 * can be read, such as a progressive one, or @ref PIX_JPEG_CAPACITY are
 * being decoded.
 */
pix_jpeg_t *pix_jpeg_init(sys_iostream_t *stream);

/**
 * @brief Release an image, without closing its stream.
 * @ingroup PixelJPEG
 * @param jpeg The image, or `NULL`.
 */
void pix_jpeg_deinit(pix_jpeg_t *jpeg);

/** @} */

///////////////////////////////////////////////////////////////////////////////
// PROPERTIES

/** @name Properties
 * @{ */

/**
 * @brief An image's size, in pixels, at its full size.
 * @ingroup PixelJPEG
 * @param jpeg The image.
 * @return Its size, or zero if @p jpeg is `NULL`.
 */
pix_size_t pix_jpeg_size(const pix_jpeg_t *jpeg);

/**
 * @brief The smallest scale which fits an image within a size.
 * @ingroup PixelJPEG
 * @param jpeg The image.
 * @param size The size it's to fit, such as a display's.
 * @return From 0, its full size, to @ref PIX_JPEG_SCALE_MAX, 1/8, which it
 * may still be larger than.
 */
uint8_t pix_jpeg_scale_to_fit(const pix_jpeg_t *jpeg, pix_size_t size);

/** @} */

///////////////////////////////////////////////////////////////////////////////
// METHODS

/** @name Methods
 * @{ */

/**
 * @brief Decode an image into a bitmap, once.
 * @ingroup PixelJPEG
 * @param jpeg The image.
 * @param bitmap The bitmap, of any format, which what's outside of is left
 * out. Its compositing mode is kept, and each pixel's set outright.
 * @param origin Where its top left corner is drawn, which can be outside the
 * bitmap, to draw part of it.
 * @param scale Its size: 0 for its full size, or 1, 2 or 3 for 1/2, 1/4 or
 * 1/8 of it.
 * @return `true` if it's drawn, or `false` if an argument's invalid, it's
 * been drawn already, the stream can't be read, or the image is corrupt, in
 * which case what's been drawn of it stays.
 *
 * It's drawn from the top, in blocks of 8 or 16 rows, and stops once it's
 * past the bitmap's bottom.
 */
bool pix_jpeg_draw(pix_jpeg_t *jpeg, pix_bitmap_t *bitmap, pix_point_t origin,
                   uint8_t scale);

/** @} */

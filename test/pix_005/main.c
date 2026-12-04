#include "images.h"
#include <picofuse/pix.h>
#include <picofuse/sys.h>
#include <string.h>
#include <test/test.h>

// pix_jpeg_*: JPEGs from a stream, of 32x32 in four colored quadrants, drawn
// into bitmaps: at their size, 4:4:4 and 4:2:0, into RGB888 and RGB565; with
// their Huffman tables swapped; at half; at an origin, clipped; into a bitmap
// shorter than it, which stops once it's past its bottom; and grayscale. The scale which fits, the pool,
// and a second draw refused, as are a stream which isn't a JPEG, and a
// progressive one.

#define SIZE 32

// A stream of bytes, written into a buffer and read from its start
static char buffer[1024];
static sys_iostream_t *stream_of(const unsigned char *bytes, size_t length) {
  sys_iostream_t *stream = sys_string_open(buffer, sizeof(buffer));
  test_assert(stream != NULL);
  test_assert(sys_iostream_write(stream, (const char *)bytes, length) == length);
  test_assert(sys_iostream_seek(stream, 0, true) == 0);
  return stream;
}

// Whether a pixel's near a color, as JPEG's lossy
static bool near(pix_bitmap_t *bitmap, int x, int y, pix_color_t want) {
  pix_color_t got = pix_bitmap_get_pixel(bitmap, (pix_point_t){(int16_t)x, (int16_t)y});
  for (int shift = 8; shift <= 24; shift += 8) {
    int a = (int)((got >> shift) & 0xFF), b = (int)((want >> shift) & 0xFF);
    if (a - b > 24 || b - a > 24) {
      sys_printf("[pix_005] (%d,%d) is %08x, not near %08x\n", x, y, (unsigned)got,
                 (unsigned)want);
      return false;
    }
  }
  return true;
}

// The four quadrants' middles, at a size
static void check_quadrants(pix_bitmap_t *bitmap, int size) {
  int q = size / 4;
  test_assert(near(bitmap, q, q, PIX_COLOR_RED));
  test_assert(near(bitmap, 3 * q, q, PIX_COLOR_GREEN));
  test_assert(near(bitmap, q, 3 * q, PIX_COLOR_BLUE));
  test_assert(near(bitmap, 3 * q, 3 * q, PIX_COLOR_WHITE));
}

// Decodes an image into a bitmap, at an origin and a scale
static bool draw(const unsigned char *bytes, size_t length, pix_bitmap_t *bitmap,
                 pix_point_t origin, uint8_t scale) {
  sys_iostream_t *stream = stream_of(bytes, length);
  pix_jpeg_t *jpeg = pix_jpeg_init(stream);
  test_assert(jpeg != NULL);
  bool drawn = pix_jpeg_draw(jpeg, bitmap, origin, scale);
  pix_jpeg_deinit(jpeg);
  sys_iostream_close(stream);
  return drawn;
}

test_main_sys(0) {
  static uint8_t rgb[SIZE][SIZE * 3];
  pix_bitmap_t bitmap = {.data = rgb,
                         .size = {.w = SIZE, .h = SIZE},
                         .stride = sizeof(rgb[0]),
                         .fmt = PIX_FMT_RGB888,
                         .op = PIX_BLEND};

  // Its size, the scale which fits, the pool, and once
  sys_iostream_t *stream = stream_of(quad_jpg, quad_jpg_len);
  pix_jpeg_t *jpeg = pix_jpeg_init(stream);
  test_assert(jpeg != NULL);
  pix_size_t size = pix_jpeg_size(jpeg);
  test_assert(size.w == SIZE && size.h == SIZE);
  test_assert(pix_jpeg_scale_to_fit(jpeg, (pix_size_t){SIZE, SIZE}) == 0);
  test_assert(pix_jpeg_scale_to_fit(jpeg, (pix_size_t){16, 20}) == 1);
  test_assert(pix_jpeg_scale_to_fit(jpeg, (pix_size_t){5, 5}) == 3);
  test_assert(pix_jpeg_scale_to_fit(jpeg, (pix_size_t){1, 1}) == PIX_JPEG_SCALE_MAX);
#if PIX_JPEG_CAPACITY == 1
  test_assert(pix_jpeg_init(stream) == NULL); // the pool's full
#endif
  test_assert(!pix_jpeg_draw(jpeg, &bitmap, (pix_point_t){0, 0}, PIX_JPEG_SCALE_MAX + 1));
  test_assert(!pix_jpeg_draw(jpeg, NULL, (pix_point_t){0, 0}, 0));
  test_assert(pix_jpeg_draw(jpeg, &bitmap, (pix_point_t){0, 0}, 0));
  test_assert(bitmap.op == PIX_BLEND); // its mode's kept
  check_quadrants(&bitmap, SIZE);
  test_assert(!pix_jpeg_draw(jpeg, &bitmap, (pix_point_t){0, 0}, 0)); // once
  pix_jpeg_deinit(jpeg);
  sys_iostream_close(stream);

  // 4:2:0, as most are
  memset(rgb, 0, sizeof(rgb));
  test_assert(draw(quad420_jpg, quad420_jpg_len, &bitmap, (pix_point_t){0, 0}, 0));
  check_quadrants(&bitmap, SIZE);

  // Its Huffman tables the other way round, as the scan's header says
  memset(rgb, 0, sizeof(rgb));
  test_assert(draw(swapped_jpg, swapped_jpg_len, &bitmap, (pix_point_t){0, 0}, 0));
  check_quadrants(&bitmap, SIZE);

  // At half, and at an origin, which only the bottom right quadrant's within
  memset(rgb, 0, sizeof(rgb));
  test_assert(draw(quad_jpg, quad_jpg_len, &bitmap, (pix_point_t){0, 0}, 1));
  check_quadrants(&bitmap, SIZE / 2);
  test_assert(near(&bitmap, SIZE - 1, SIZE - 1, PIX_COLOR_BLACK)); // not drawn
  memset(rgb, 0, sizeof(rgb));
  test_assert(draw(quad_jpg, quad_jpg_len, &bitmap, (pix_point_t){-16, -16}, 0));
  test_assert(near(&bitmap, 4, 4, PIX_COLOR_WHITE));
  test_assert(near(&bitmap, 20, 20, PIX_COLOR_BLACK));

  // Shorter than it, so it stops past its bottom
  pix_bitmap_t strip = bitmap;
  strip.size.h = 4;
  memset(rgb, 0, sizeof(rgb));
  test_assert(draw(quad_jpg, quad_jpg_len, &strip, (pix_point_t){0, 0}, 0));
  test_assert(near(&bitmap, 4, 2, PIX_COLOR_RED));
  test_assert(near(&bitmap, 4, 12, PIX_COLOR_BLACK));

  // Into RGB565, as the Presto's display is
  static uint16_t rgb565[SIZE][SIZE];
  pix_bitmap_t bitmap565 = {.data = rgb565,
                            .size = {.w = SIZE, .h = SIZE},
                            .stride = sizeof(rgb565[0]),
                            .fmt = PIX_FMT_RGB565,
                            .op = PIX_SET};
  test_assert(draw(quad_jpg, quad_jpg_len, &bitmap565, (pix_point_t){0, 0}, 0));
  check_quadrants(&bitmap565, SIZE);

  // Grayscale, in grays
  memset(rgb, 0, sizeof(rgb));
  test_assert(draw(gray_jpg, gray_jpg_len, &bitmap, (pix_point_t){0, 0}, 0));
  test_assert(near(&bitmap, 24, 24, PIX_COLOR_WHITE));
  pix_color_t red = pix_bitmap_get_pixel(&bitmap, (pix_point_t){8, 8});
  test_assert(((red >> 24) & 0xFF) == ((red >> 16) & 0xFF) && ((red >> 16) & 0xFF) == ((red >> 8) & 0xFF));

  // Refused: none, not a JPEG, and progressive
  test_assert(pix_jpeg_init(NULL) == NULL);
  static const unsigned char text[] = "not a JPEG";
  stream = stream_of(text, sizeof(text) - 1);
  test_assert(pix_jpeg_init(stream) == NULL);
  sys_iostream_close(stream);
  stream = stream_of(prog_jpg, prog_jpg_len);
  test_assert(pix_jpeg_init(stream) == NULL);
  sys_iostream_close(stream);

  // And none's left taken
  stream = stream_of(quad_jpg, quad_jpg_len);
  jpeg = pix_jpeg_init(stream);
  test_assert(jpeg != NULL);
  pix_jpeg_deinit(jpeg);
  sys_iostream_close(stream);
}

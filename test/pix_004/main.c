#include <picofuse/pix.h>
#include <picofuse/sys.h>
#include <string.h>
#include <test/test.h>

// PIX_FMT_GRAY4: 4 bits a pixel, row by row, the leftmost pixel in a byte's
// high nibble, 0 black and 15 white, with a color's gray the nearest of sixteen
// to its brightness: pixels, fills across bytes, blending and lines.

#define W 9
#define H 3

test_main_sys(0) {
  uint8_t data[H][6]; // 5 bytes of 9 pixels, and padding, so the stride's wider
  memset(data, 0x00, sizeof(data));
  pix_bitmap_t bitmap = {.data = data,
                         .size = {.w = W, .h = H},
                         .stride = sizeof(data[0]),
                         .fmt = PIX_FMT_GRAY4,
                         .op = PIX_SET};

  // A pixel's nibble, and what it reads back as
  pix_bitmap_set_pixel(&bitmap, (pix_point_t){.x = 0, .y = 0}, PIX_COLOR_WHITE);
  pix_bitmap_set_pixel(&bitmap, (pix_point_t){.x = 3, .y = 1}, PIX_COLOR_WHITE);
  test_assert(data[0][0] == 0xF0 && data[1][1] == 0x0F);
  test_assert(pix_bitmap_get_pixel(&bitmap, (pix_point_t){.x = 0, .y = 0}) == PIX_COLOR_WHITE);
  test_assert(pix_bitmap_get_pixel(&bitmap, (pix_point_t){.x = 1, .y = 0}) == PIX_COLOR_BLACK);
  pix_bitmap_set_pixel(&bitmap, (pix_point_t){.x = 0, .y = 0}, PIX_COLOR_BLACK);
  test_assert(data[0][0] == 0x00);

  // Grays: each of the sixteen reads back as itself, and a color is the
  // nearest, with green counting most
  for (uint8_t level = 0; level < 16; level++) {
    uint8_t v = (uint8_t)(level * 17);
    pix_bitmap_set_pixel(&bitmap, (pix_point_t){.x = 2, .y = 2}, PIX_COLOR_RGB(v, v, v));
    test_assert((data[2][1] >> 4) == level);
    test_assert(pix_bitmap_get_pixel(&bitmap, (pix_point_t){.x = 2, .y = 2}) ==
                PIX_COLOR_RGB(v, v, v));
  }
  pix_bitmap_set_pixel(&bitmap, (pix_point_t){.x = 2, .y = 2}, PIX_COLOR_RGB(0x80, 0x80, 0x80));
  test_assert((data[2][1] >> 4) == 8); // 128 is nearer 136 (8) than 119 (7)
  pix_bitmap_set_pixel(&bitmap, (pix_point_t){.x = 2, .y = 2}, PIX_COLOR_GREEN);
  test_assert((data[2][1] >> 4) == 11); // 7/10 of white, 10.5 rounded up
  pix_bitmap_set_pixel(&bitmap, (pix_point_t){.x = 2, .y = 2}, PIX_COLOR_RED);
  test_assert((data[2][1] >> 4) == 3);

  // A fill across bytes, from an odd pixel to an even one, which leaves the
  // nibbles either side, and the padding
  memset(data, 0x00, sizeof(data));
  pix_bitmap_fill_rect(&bitmap, (pix_point_t){.x = 1, .y = 0}, (pix_size_t){.w = 6, .h = 2},
                       PIX_COLOR_WHITE);
  test_assert(data[0][0] == 0x0F && data[0][1] == 0xFF && data[0][2] == 0xFF &&
              data[0][3] == 0xF0);
  test_assert(data[1][0] == 0x0F && data[1][3] == 0xF0);
  test_assert(data[2][0] == 0x00 && data[0][5] == 0x00);
  pix_bitmap_fill_rect(&bitmap, (pix_point_t){.x = 2, .y = 0}, (pix_size_t){.w = 2, .h = 1},
                       PIX_COLOR_RGB(0x88, 0x88, 0x88));
  test_assert(data[0][0] == 0x0F && data[0][1] == 0x88 && data[0][2] == 0xFF);

  // Clipped to the bitmap
  pix_bitmap_fill_rect(&bitmap, (pix_point_t){.x = 7, .y = 2}, (pix_size_t){.w = 10, .h = 5},
                       PIX_COLOR_WHITE);
  test_assert(data[2][3] == 0x0F && data[2][4] == 0xF0 && data[2][5] == 0x00);

  // Blending: transparent changes nothing, and translucent mixes with what's
  // there
  pix_bitmap_set_op(&bitmap, PIX_BLEND);
  pix_bitmap_set_pixel(&bitmap, (pix_point_t){.x = 1, .y = 0}, PIX_COLOR_NONE);
  test_assert(pix_bitmap_get_pixel(&bitmap, (pix_point_t){.x = 1, .y = 0}) == PIX_COLOR_WHITE);
  pix_bitmap_set_pixel(&bitmap, (pix_point_t){.x = 1, .y = 0}, PIX_COLOR_RGBA(0, 0, 0, 0x80));
  uint8_t half = data[0][0] & 0x0F;
  test_assert(half == 7 || half == 8);
  pix_bitmap_fill_rect(&bitmap, (pix_point_t){.x = 4, .y = 1}, (pix_size_t){.w = 2, .h = 1},
                       PIX_COLOR_RGBA(0, 0, 0, 0x80));
  test_assert(data[1][2] == half * 0x11);

  // A line, which is a fill
  pix_bitmap_set_op(&bitmap, PIX_SET);
  pix_bitmap_draw_line(&bitmap, (pix_point_t){.x = 0, .y = 2}, (pix_point_t){.x = 3, .y = 2},
                       PIX_COLOR_WHITE);
  test_assert(data[2][0] == 0xFF && data[2][1] == 0xFF);
}

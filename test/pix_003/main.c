#include <picofuse/pix.h>
#include <picofuse/sys.h>
#include <string.h>
#include <test/test.h>

// PIX_FMT_MONO: 1 bit a pixel, row by row, the leftmost pixel in a byte's most
// significant bit, and 1 white, with a color white if it's at least half as
// bright as white: pixels, fills across bytes, blending and lines.

#define W 20
#define H 3

test_main_sys(0) {
  uint8_t data[H][4]; // 3 bytes of 20 pixels, and padding, so the stride's wider
  memset(data, 0x00, sizeof(data));
  pix_bitmap_t bitmap = {.data = data,
                         .size = {.w = W, .h = H},
                         .stride = sizeof(data[0]),
                         .fmt = PIX_FMT_MONO,
                         .op = PIX_SET};

  // A pixel's bit, and what it reads back as
  pix_bitmap_set_pixel(&bitmap, (pix_point_t){.x = 0, .y = 0}, PIX_COLOR_WHITE);
  pix_bitmap_set_pixel(&bitmap, (pix_point_t){.x = 9, .y = 1}, PIX_COLOR_WHITE);
  test_assert(data[0][0] == 0x80 && data[1][1] == 0x40);
  test_assert(pix_bitmap_get_pixel(&bitmap, (pix_point_t){.x = 0, .y = 0}) == PIX_COLOR_WHITE);
  test_assert(pix_bitmap_get_pixel(&bitmap, (pix_point_t){.x = 1, .y = 0}) == PIX_COLOR_BLACK);
  pix_bitmap_set_pixel(&bitmap, (pix_point_t){.x = 0, .y = 0}, PIX_COLOR_BLACK);
  test_assert(data[0][0] == 0x00);

  // Colors: half as bright as white or more is white, and green counts most
  pix_bitmap_set_pixel(&bitmap, (pix_point_t){.x = 2, .y = 2}, PIX_COLOR_RGB(0x90, 0x90, 0x90));
  pix_bitmap_set_pixel(&bitmap, (pix_point_t){.x = 3, .y = 2}, PIX_COLOR_RGB(0x70, 0x70, 0x70));
  pix_bitmap_set_pixel(&bitmap, (pix_point_t){.x = 4, .y = 2}, PIX_COLOR_GREEN);
  pix_bitmap_set_pixel(&bitmap, (pix_point_t){.x = 5, .y = 2}, PIX_COLOR_RED);
  pix_bitmap_set_pixel(&bitmap, (pix_point_t){.x = 6, .y = 2},
                       PIX_COLOR_RGB(127, 128, 125)); // exactly half, 1275 of 2550
  pix_bitmap_set_pixel(&bitmap, (pix_point_t){.x = 7, .y = 2},
                       PIX_COLOR_RGB(127, 128, 124)); // just under
  test_assert(data[2][0] == 0x2A); // x 2, 4 and 6

  // A fill across bytes, from the middle of one to the middle of another,
  // which leaves the bits either side, and the padding
  memset(data, 0x00, sizeof(data));
  pix_bitmap_fill_rect(&bitmap, (pix_point_t){.x = 3, .y = 0}, (pix_size_t){.w = 15, .h = 2},
                       PIX_COLOR_WHITE);
  test_assert(data[0][0] == 0x1F && data[0][1] == 0xFF && data[0][2] == 0xC0);
  test_assert(data[1][0] == 0x1F && data[1][1] == 0xFF && data[1][2] == 0xC0);
  test_assert(data[2][0] == 0x00 && data[0][3] == 0x00);
  pix_bitmap_fill_rect(&bitmap, (pix_point_t){.x = 8, .y = 0}, (pix_size_t){.w = 8, .h = 1},
                       PIX_COLOR_BLACK);
  test_assert(data[0][0] == 0x1F && data[0][1] == 0x00 && data[0][2] == 0xC0);

  // Clipped to the bitmap
  pix_bitmap_fill_rect(&bitmap, (pix_point_t){.x = 16, .y = 2}, (pix_size_t){.w = 10, .h = 5},
                       PIX_COLOR_WHITE);
  test_assert(data[2][2] == 0xF0 && data[2][3] == 0x00);

  // Blending: transparent changes nothing, and translucent mixes with what's
  // there before it's black or white
  pix_bitmap_set_op(&bitmap, PIX_BLEND);
  pix_bitmap_set_pixel(&bitmap, (pix_point_t){.x = 3, .y = 0}, PIX_COLOR_NONE);
  test_assert(pix_bitmap_get_pixel(&bitmap, (pix_point_t){.x = 3, .y = 0}) == PIX_COLOR_WHITE);
  pix_bitmap_set_pixel(&bitmap, (pix_point_t){.x = 3, .y = 0}, PIX_COLOR_RGBA(0, 0, 0, 0x40));
  test_assert(pix_bitmap_get_pixel(&bitmap, (pix_point_t){.x = 3, .y = 0}) == PIX_COLOR_WHITE);
  pix_bitmap_set_pixel(&bitmap, (pix_point_t){.x = 3, .y = 0}, PIX_COLOR_RGBA(0, 0, 0, 0xC0));
  test_assert(pix_bitmap_get_pixel(&bitmap, (pix_point_t){.x = 3, .y = 0}) == PIX_COLOR_BLACK);
  pix_bitmap_fill_rect(&bitmap, (pix_point_t){.x = 0, .y = 1}, (pix_size_t){.w = 8, .h = 1},
                       PIX_COLOR_RGBA(0, 0, 0, 0xC0));
  test_assert(data[1][0] == 0x00);

  // A line, which is a fill
  pix_bitmap_set_op(&bitmap, PIX_SET);
  pix_bitmap_draw_line(&bitmap, (pix_point_t){.x = 0, .y = 2}, (pix_point_t){.x = 7, .y = 2},
                       PIX_COLOR_WHITE);
  test_assert(data[2][0] == 0xFF);
}

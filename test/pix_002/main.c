#include <picofuse/pix.h>
#include <picofuse/sys.h>
#include <string.h>
#include <test/test.h>

// PIX_FMT_XRGB8888: the bytes are blue, green, red and an unused one, as
// Linux DRM's XRGB8888, it reads back opaque, and blends onto what's there.

#define W 4
#define H 3

test_main_sys(0) {
  uint8_t data[H][W * 4 + 8]; // a stride wider than the row, as DRM's can be
  memset(data, 0xAA, sizeof(data));
  pix_bitmap_t bitmap = {.data = data,
                         .size = {.w = W, .h = H},
                         .stride = sizeof(data[0]),
                         .fmt = PIX_FMT_XRGB8888,
                         .op = PIX_SET};

  // A pixel's bytes, and what it reads back as
  pix_bitmap_set_pixel(&bitmap, (pix_point_t){.x = 1, .y = 2}, PIX_COLOR_RGBA(0x11, 0x22, 0x33, 0x44));
  test_assert(data[2][4] == 0x33 && data[2][5] == 0x22 && data[2][6] == 0x11 && data[2][7] == 0);
  test_assert(pix_bitmap_get_pixel(&bitmap, (pix_point_t){.x = 1, .y = 2}) ==
              PIX_COLOR_RGBA(0x11, 0x22, 0x33, 0xFF));
  test_assert(data[2][0] == 0xAA && data[2][8] == 0xAA); // its neighbours

  // A fill, within the rectangle and the stride
  pix_bitmap_fill_rect(&bitmap, (pix_point_t){0}, (pix_size_t){.w = W, .h = 2}, PIX_COLOR_RED);
  for (int y = 0; y < 2; y++) {
    for (int x = 0; x < W; x++) {
      test_assert(data[y][x * 4] == 0 && data[y][x * 4 + 1] == 0 && data[y][x * 4 + 2] == 0xFF &&
                  data[y][x * 4 + 3] == 0);
    }
    test_assert(data[y][W * 4] == 0xAA); // the padding past the row
  }
  test_assert(data[2][0] == 0xAA); // the row below

  // Blending half of blue onto red, and transparent onto it, which changes
  // nothing
  pix_bitmap_set_op(&bitmap, PIX_BLEND);
  pix_bitmap_set_pixel(&bitmap, (pix_point_t){.x = 0, .y = 0}, PIX_COLOR_RGBA(0, 0, 0xFF, 0x80));
  pix_color_t mixed = pix_bitmap_get_pixel(&bitmap, (pix_point_t){.x = 0, .y = 0});
  test_assert(pix_color_a(mixed) == 0xFF);
  test_assert(pix_color_r(mixed) > 0x70 && pix_color_r(mixed) < 0x90);
  test_assert(pix_color_b(mixed) > 0x70 && pix_color_b(mixed) < 0x90);
  pix_bitmap_set_pixel(&bitmap, (pix_point_t){.x = 1, .y = 0}, PIX_COLOR_NONE);
  test_assert(pix_bitmap_get_pixel(&bitmap, (pix_point_t){.x = 1, .y = 0}) == PIX_COLOR_RED);
  pix_bitmap_fill_rect(&bitmap, (pix_point_t){.x = 2, .y = 0}, (pix_size_t){.w = 2, .h = 1},
                       PIX_COLOR_RGBA(0, 0xFF, 0, 0x80));
  pix_color_t green = pix_bitmap_get_pixel(&bitmap, (pix_point_t){.x = 3, .y = 0});
  test_assert(pix_color_g(green) > 0x70 && pix_color_r(green) > 0x70 && pix_color_b(green) == 0);

  // A line, which is a fill
  pix_bitmap_set_op(&bitmap, PIX_SET);
  pix_bitmap_draw_line(&bitmap, (pix_point_t){.x = 0, .y = 1}, (pix_point_t){.x = 3, .y = 1}, PIX_COLOR_WHITE);
  test_assert(pix_bitmap_get_pixel(&bitmap, (pix_point_t){.x = 2, .y = 1}) == PIX_COLOR_WHITE);
}

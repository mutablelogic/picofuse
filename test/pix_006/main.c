#include <picofuse/pix.h>
#include <picofuse/sys.h>
#include <string.h>
#include <test/test.h>

// PIX_FMT_RGB565: each channel rounded to the nearest of its 32 or 64 levels, as
// a GPU does (#142), and read back with its high bits repeated in the low ones,
// so black and white are themselves, and a pixel read back and set again is the
// same pixel. Fills store the same as pixels, and blending a half over black
// lands between.

// A pixel's 16 bits, as stored
static uint16_t _packed(const pix_bitmap_t *bitmap, pix_point_t point) {
  uint16_t packed;
  memcpy(&packed, (const uint8_t *)bitmap->data + point.y * bitmap->stride + point.x * 2,
         sizeof(packed));
  return packed;
}

test_main_sys(0) {
  uint16_t data[2][3];
  memset(data, 0, sizeof(data));
  pix_bitmap_t bitmap = {.data = data,
                         .size = {.w = 3, .h = 2},
                         .stride = sizeof(data[0]),
                         .fmt = PIX_FMT_RGB565,
                         .op = PIX_SET};
  pix_point_t origin = {0, 0};

  // Black and white, and the primaries, are themselves
  static const pix_color_t exact[] = {PIX_COLOR_BLACK, PIX_COLOR_WHITE, PIX_COLOR_RED,
                                      PIX_COLOR_RGB(0, 255, 0), PIX_COLOR_RGB(0, 0, 255)};
  for (size_t i = 0; i < sizeof(exact) / sizeof(exact[0]); i++) {
    pix_bitmap_set_pixel(&bitmap, origin, exact[i]);
    test_assert(pix_bitmap_get_pixel(&bitmap, origin) == exact[i]);
  }
  test_assert(_packed(&bitmap, origin) == 0x001F);

  // Rounded, not truncated: 0xC0 blue is 23.3 of 31, so 23, read back as 0xBD;
  // 0x04 is 0.49 of 31, so 0, and 0x05 is 0.61, so 1
  pix_bitmap_set_pixel(&bitmap, origin, PIX_COLOR_RGB(0, 0, 0xC0));
  test_assert(_packed(&bitmap, origin) == 23);
  test_assert(pix_bitmap_get_pixel(&bitmap, origin) == PIX_COLOR_RGB(0, 0, 0xBD));
  pix_bitmap_set_pixel(&bitmap, origin, PIX_COLOR_RGB(0x04, 0x02, 0x04));
  test_assert(_packed(&bitmap, origin) == 0);
  pix_bitmap_set_pixel(&bitmap, origin, PIX_COLOR_RGB(0x05, 0x03, 0x05));
  test_assert(_packed(&bitmap, origin) == ((1 << 11) | (1 << 5) | 1));

  // Each level of each channel, and the nearest to every value
  for (unsigned v = 0; v < 256; v++) {
    pix_bitmap_set_pixel(&bitmap, origin, PIX_COLOR_RGB((uint8_t)v, (uint8_t)v, (uint8_t)v));
    uint16_t packed = _packed(&bitmap, origin);
    unsigned r = packed >> 11, g = (packed >> 5) & 0x3F, b = packed & 0x1F;
    test_assert(r == b);
    test_assert(r == (v * 31 * 2 + 255) / 510); // v * 31 / 255, rounded
    test_assert(g == (v * 63 * 2 + 255) / 510);
  }

  // Read back and set again, every pixel's the same
  for (unsigned packed = 0; packed < 0x10000; packed++) {
    uint16_t value = (uint16_t)packed;
    memcpy(&data[0][0], &value, sizeof(value));
    pix_color_t color = pix_bitmap_get_pixel(&bitmap, origin);
    pix_bitmap_set_pixel(&bitmap, origin, color);
    test_assert(_packed(&bitmap, origin) == value);
  }

  // A fill stores what a pixel does
  pix_bitmap_set_pixel(&bitmap, origin, PIX_COLOR_RGB(0x12, 0xC0, 0x87));
  uint16_t want = _packed(&bitmap, origin);
  pix_bitmap_fill_rect(&bitmap, origin, bitmap.size, PIX_COLOR_RGB(0x12, 0xC0, 0x87));
  for (int16_t y = 0; y < 2; y++) {
    for (int16_t x = 0; x < 3; x++) {
      test_assert(_packed(&bitmap, (pix_point_t){x, y}) == want);
    }
  }

  // Half of white over black, blended, is between
  pix_bitmap_fill_rect(&bitmap, origin, bitmap.size, PIX_COLOR_BLACK);
  bitmap.op = PIX_BLEND;
  pix_bitmap_set_pixel(&bitmap, origin, PIX_COLOR_RGBA(255, 255, 255, 128));
  pix_color_t half = pix_bitmap_get_pixel(&bitmap, origin);
  sys_printf("[pix_006] half white over black reads %08x\n", (unsigned)half);
  test_assert(pix_color_r(half) >= 0x78 && pix_color_r(half) <= 0x88);
  test_assert(pix_color_r(half) == pix_color_b(half));
}

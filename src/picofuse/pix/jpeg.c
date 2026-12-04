#include "tjpgd.h"
#include <picofuse/pix/jpeg.h>
#include <picofuse/sys.h>

///////////////////////////////////////////////////////////////////////////////
// GLOBALS

// The work area TJpgDec's tables and buffers are in, which most images need
// about 3.4 KB of, with JD_FASTDECODE 1
#define PIX_JPEG_WORK_SIZE 4096u

///////////////////////////////////////////////////////////////////////////////
// TYPES

struct pix_jpeg_t {
  sys_atomic_t used;      // 1 while it's someone's
  bool drawn;             // jd_decomp() reads the stream once
  JDEC jdec;
  sys_iostream_t *stream;

  // While it's drawn
  pix_bitmap_t *bitmap;
  pix_point_t origin;

  uint8_t work[PIX_JPEG_WORK_SIZE] __attribute__((aligned(8)));
};

static pix_jpeg_t _pix_jpeg_pool[PIX_JPEG_CAPACITY];

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

// TJpgDec's input: n bytes read into buf, or skipped without it, as many as
// there are, as a stream can return fewer than asked for
static size_t _pix_jpeg_input(JDEC *jdec, uint8_t *buf, size_t n) {
  pix_jpeg_t *jpeg = (pix_jpeg_t *)jdec->device;
  size_t done = 0;
  char skipped[64];
  while (done < n) {
    size_t want = n - done;
    char *into = skipped;
    if (buf != NULL) {
      into = (char *)buf + done;
    } else if (want > sizeof(skipped)) {
      want = sizeof(skipped);
    }
    size_t read = sys_iostream_read(jpeg->stream, into, want);
    if (read == 0) {
      break; // the end
    }
    done += read;
  }
  return done;
}

// TJpgDec's output: a block of RGB888 pixels, set in the bitmap where it's
// within it. Returns 0, which stops it, once the block's past its bottom, as
// the blocks come from the top.
static int _pix_jpeg_output(JDEC *jdec, void *data, JRECT *rect) {
  pix_jpeg_t *jpeg = (pix_jpeg_t *)jdec->device;
  pix_bitmap_t *bitmap = jpeg->bitmap;
  int32_t top = (int32_t)jpeg->origin.y + rect->top;
  if (top >= (int32_t)bitmap->size.h) {
    return 0;
  }
  const uint8_t *rgb = (const uint8_t *)data;
  for (int32_t y = rect->top; y <= rect->bottom; y++) {
    int32_t by = (int32_t)jpeg->origin.y + y;
    for (int32_t x = rect->left; x <= rect->right; x++, rgb += 3) {
      int32_t bx = (int32_t)jpeg->origin.x + x;
      if (bx < 0 || by < 0 || bx >= (int32_t)bitmap->size.w || by >= (int32_t)bitmap->size.h) {
        continue;
      }
      pix_color_t color = ((pix_color_t)rgb[0] << 24) | ((pix_color_t)rgb[1] << 16) |
                          ((pix_color_t)rgb[2] << 8) | 0xFFu;
      pix_bitmap_set_pixel(bitmap, (pix_point_t){(int16_t)bx, (int16_t)by}, color);
    }
  }
  return 1;
}

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

pix_jpeg_t *pix_jpeg_init(sys_iostream_t *stream) {
  if (stream == NULL) {
    return NULL;
  }
  pix_jpeg_t *jpeg = NULL;
  for (size_t i = 0; jpeg == NULL && i < PIX_JPEG_CAPACITY; i++) {
    uint32_t unused = 0;
    if (sys_atomic_compare_swap(&_pix_jpeg_pool[i].used, &unused, 1)) {
      jpeg = &_pix_jpeg_pool[i];
    }
  }
  if (jpeg == NULL) {
    return NULL;
  }
  jpeg->stream = stream;
  jpeg->drawn = false;
  jpeg->bitmap = NULL;
  if (jd_prepare(&jpeg->jdec, _pix_jpeg_input, jpeg->work, sizeof(jpeg->work), jpeg) != JDR_OK) {
    pix_jpeg_deinit(jpeg);
    return NULL;
  }
  return jpeg;
}

void pix_jpeg_deinit(pix_jpeg_t *jpeg) {
  if (jpeg == NULL) {
    return;
  }
  jpeg->stream = NULL;
  sys_atomic_set(&jpeg->used, 0);
}

///////////////////////////////////////////////////////////////////////////////
// PROPERTIES

pix_size_t pix_jpeg_size(const pix_jpeg_t *jpeg) {
  if (jpeg == NULL) {
    return (pix_size_t){0, 0};
  }
  return (pix_size_t){jpeg->jdec.width, jpeg->jdec.height};
}

uint8_t pix_jpeg_scale_to_fit(const pix_jpeg_t *jpeg, pix_size_t size) {
  pix_size_t full = pix_jpeg_size(jpeg);
  uint8_t scale = 0;
  while (scale < PIX_JPEG_SCALE_MAX &&
         ((full.w >> scale) > size.w || (full.h >> scale) > size.h)) {
    scale++;
  }
  return scale;
}

///////////////////////////////////////////////////////////////////////////////
// METHODS

bool pix_jpeg_draw(pix_jpeg_t *jpeg, pix_bitmap_t *bitmap, pix_point_t origin,
                   uint8_t scale) {
  if (jpeg == NULL || bitmap == NULL || scale > PIX_JPEG_SCALE_MAX || jpeg->drawn) {
    return false;
  }
  jpeg->drawn = true;
  jpeg->bitmap = bitmap;
  jpeg->origin = origin;

  // Each pixel's set outright, then the bitmap's mode is put back
  pix_op_t op = bitmap->op;
  pix_bitmap_set_op(bitmap, PIX_SET);
  JRESULT result = jd_decomp(&jpeg->jdec, _pix_jpeg_output, scale);
  pix_bitmap_set_op(bitmap, op);
  jpeg->bitmap = NULL;

  // Stopped past the bitmap's bottom is drawn
  return result == JDR_OK || result == JDR_INTR;
}

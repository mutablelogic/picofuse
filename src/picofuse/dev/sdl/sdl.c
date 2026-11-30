#include "../../pix/private.h"
#include "private.h"
#include <SDL3/SDL.h>
#include <picofuse/dev/sdl.h>
#include <picofuse/sys.h>
#include <string.h>

///////////////////////////////////////////////////////////////////////////////
// TYPES

// Backend-private per-display state
typedef struct {
  SDL_Window *window;
  SDL_Renderer *renderer;
  SDL_Texture *texture;
  // The last PIX_FMT_MONO source drawn by blit_mono, as a white texture whose
  // alpha is its bits, and what it was made from
  SDL_Texture *mono;
  const void *mono_data;
  size_t mono_stride;
  pix_size_t mono_size;
} _dev_sdl_ctx_t;

_Static_assert(sizeof(_dev_sdl_ctx_t) <= PIX_DISPLAY_CONTEXT_SIZE,
               "_dev_sdl_ctx_t exceeds PIX_DISPLAY_CONTEXT_SIZE");

///////////////////////////////////////////////////////////////////////////////
// GLOBALS

// Retain count gating the shared SDL subsystem (SDL_Init/SDL_Quit)
static sys_atomic_t _dev_sdl_retain = {0};

///////////////////////////////////////////////////////////////////////////////
// OPS DECLARATIONS

static pix_bitmap_t *_dev_sdl_lock(pix_display_t *display);
static void _dev_sdl_unlock(pix_display_t *display);
static bool _dev_sdl_poll(pix_display_t *display);
static void _dev_sdl_deinit(pix_display_t *display);

static const pix_display_ops_t _dev_sdl_ops = {
    .lock = _dev_sdl_lock,
    .unlock = _dev_sdl_unlock,
    .poll = _dev_sdl_poll,
    .deinit = _dev_sdl_deinit,
};

static pix_color_t _dev_sdl_bitmap_get_pixel(const pix_bitmap_t *bitmap,
                                             pix_point_t point);
static void _dev_sdl_bitmap_set_pixel(pix_bitmap_t *bitmap, pix_point_t point,
                                      pix_color_t color);
static void _dev_sdl_bitmap_fill_rect(pix_bitmap_t *bitmap, pix_point_t origin,
                                      pix_size_t size, pix_color_t color);
static void _dev_sdl_bitmap_draw_line(pix_bitmap_t *bitmap, pix_point_t a,
                                      pix_point_t b, pix_color_t color);
static bool _dev_sdl_bitmap_blit(pix_bitmap_t *bitmap, pix_point_t origin,
                                 const pix_bitmap_t *src, pix_point_t src_origin,
                                 pix_size_t size);
static bool _dev_sdl_bitmap_blit_mono(pix_bitmap_t *bitmap, pix_point_t origin,
                                      const pix_bitmap_t *src, pix_point_t src_origin,
                                      pix_size_t size, pix_color_t color);

// GPU-accelerated ops for a bitmap returned by _dev_sdl_lock() - this
// display's ctx->texture is SDL_TEXTUREACCESS_TARGET (see
// _dev_sdl_create_texture()), which can't be SDL_LockTexture()'d for direct
// CPU access at all, so bitmap->data stays NULL the whole time it's locked
// and the pix_bitmap_*() direct-memory fallback has nothing to fall back
// to - every op here exists to cover for that.
static const pix_bitmap_ops_t _dev_sdl_bitmap_ops = {
    .get_pixel = _dev_sdl_bitmap_get_pixel,
    .set_pixel = _dev_sdl_bitmap_set_pixel,
    .fill_rect = _dev_sdl_bitmap_fill_rect,
    .draw_line = _dev_sdl_bitmap_draw_line,
    .blit = _dev_sdl_bitmap_blit,
    .blit_mono = _dev_sdl_bitmap_blit_mono,
};

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

// Maps a pix_format_t to the matching SDL_PixelFormat, or
// SDL_PIXELFORMAT_UNKNOWN if this backend has no matching SDL format yet.
static SDL_PixelFormat _dev_sdl_pixel_format(pix_format_t format) {
  switch (format) {
  case PIX_FMT_RGBA32:
    return SDL_PIXELFORMAT_RGBA32;
  case PIX_FMT_RGB888:
    return SDL_PIXELFORMAT_RGB24;
  case PIX_FMT_RGB565:
    return SDL_PIXELFORMAT_RGB565;
  case PIX_FMT_XRGB8888:
    // SDL's packed 0xXXRRGGBB, which is these bytes on a little-endian host
    return SDL_PIXELFORMAT_XRGB8888;
  case PIX_FMT_MONO:
    break; // unsupported - see this function's own doc
  }
  return SDL_PIXELFORMAT_UNKNOWN;
}

// Creates ctx->renderer and, on top of it, ctx->texture (a render-target
// texture, ready for a future _dev_sdl_lock() to SDL_SetRenderTarget() onto
// - see its own doc on why this backend uses render-target rather than
// streaming/lock-based texture access) sized and formatted from
// display->bitmap.size/display->bitmap.fmt (the latter translated to SDL's
// own enum here - see _dev_sdl_pixel_format()). Reads size/format from
// there rather than taking its own copy, since _pix_display_alloc() already
// seeded them and they never change after - see pix_display_t::bitmap's
// own doc. ctx->window must already exist. Leaves both NULL and returns
// false on failure - never partially succeeds (a renderer with no texture
// is cleaned up before returning).
static bool _dev_sdl_create_texture(pix_display_t *display) {
  _dev_sdl_ctx_t *ctx = _pix_display_context(display);
  SDL_PixelFormat sdl_format = _dev_sdl_pixel_format(display->bitmap.fmt);
  if (sdl_format == SDL_PIXELFORMAT_UNKNOWN) {
    sys_debugf("sdl",
               "_dev_sdl_create_texture: no SDL pixel format for "
               "pix_format_t %d",
               (int)display->bitmap.fmt);
    return false;
  }

  ctx->renderer = SDL_CreateRenderer(ctx->window, NULL);
  if (ctx->renderer == NULL) {
    sys_debugf("sdl", "_dev_sdl_create_texture: SDL_CreateRenderer failed: %s",
               SDL_GetError());
    return false;
  }

  ctx->texture =
      SDL_CreateTexture(ctx->renderer, sdl_format, SDL_TEXTUREACCESS_TARGET,
                        display->bitmap.size.w, display->bitmap.size.h);
  if (ctx->texture == NULL) {
    sys_debugf("sdl", "_dev_sdl_create_texture: SDL_CreateTexture failed: %s",
               SDL_GetError());
    SDL_DestroyRenderer(ctx->renderer);
    ctx->renderer = NULL;
    return false;
  }

  return true;
}

// Reverses _dev_sdl_create_texture() - safe to call whether or not it
// (fully) succeeded, since it always leaves ctx->texture/ctx->renderer
// either both set or both NULL. Destroys the texture before the renderer
// it belongs to, and the renderer before ctx->window itself gets destroyed
// by the caller - SDL requires child objects torn down before their parent.
static void _dev_sdl_destroy_texture(_dev_sdl_ctx_t *ctx) {
  if (ctx->mono != NULL) {
    SDL_DestroyTexture(ctx->mono);
    ctx->mono = NULL;
    ctx->mono_data = NULL;
  }
  if (ctx->texture != NULL) {
    SDL_DestroyTexture(ctx->texture);
    ctx->texture = NULL;
  }
  if (ctx->renderer != NULL) {
    SDL_DestroyRenderer(ctx->renderer);
    ctx->renderer = NULL;
  }
}

// GPU-accelerated get_pixel for a bitmap _dev_sdl_lock() returned - reads
// back the single pixel via SDL_RenderReadPixels() (only ever valid while
// @p bitmap's display has ctx->texture set as the active render target,
// i.e. between a lock()/unlock() pair - see _dev_sdl_lock()'s own doc),
// converts it to the bitmap's own SDL format, then hands the raw bytes to
// pix_bitmap_get_pixel() on a throwaway one-pixel bitmap, so it decodes as a
// memory-backed bitmap of that format does - RGB565's low bits zero, rather
// than SDL's expansion of them to 0-255.
static pix_color_t _dev_sdl_bitmap_get_pixel(const pix_bitmap_t *bitmap,
                                             pix_point_t point) {
  pix_display_t *display = _pix_bitmap_display(bitmap);
  _dev_sdl_ctx_t *ctx = _pix_display_context(display);

  SDL_Rect rect = {.x = point.x, .y = point.y, .w = 1, .h = 1};
  SDL_Surface *read = SDL_RenderReadPixels(ctx->renderer, &rect);
  SDL_Surface *surface =
      read != NULL ? SDL_ConvertSurface(read, _dev_sdl_pixel_format(bitmap->fmt)) : NULL;
  SDL_DestroySurface(read);
  if (surface == NULL) {
    sys_debugf("sdl",
              "_dev_sdl_bitmap_get_pixel: SDL_RenderReadPixels failed: %s",
              SDL_GetError());
    return PIX_COLOR_NONE;
  }

  uint8_t pixel[4] = {0}; // large enough for any format this backend maps
  int bytes = SDL_BYTESPERPIXEL(surface->format);
  if (bytes > 0 && (size_t)bytes <= sizeof(pixel) && SDL_LockSurface(surface)) {
    memcpy(pixel, surface->pixels, (size_t)bytes);
    SDL_UnlockSurface(surface);
  }
  SDL_DestroySurface(surface);

  pix_bitmap_t tmp = {.data = pixel,
                      .size = {.w = 1, .h = 1},
                      .stride = sizeof(pixel),
                      .fmt = bitmap->fmt,
                      .ops = NULL};
  return pix_bitmap_get_pixel(&tmp, (pix_point_t){0});
}

// GPU-accelerated set_pixel for a bitmap _dev_sdl_lock() returned - only
// ever called while @p bitmap's display has ctx->texture set as the active
// render target (i.e. between a lock()/unlock() pair), so this draws
// straight onto it rather than the window - see _dev_sdl_lock()'s own doc.
static void _dev_sdl_bitmap_set_pixel(pix_bitmap_t *bitmap, pix_point_t point,
                                      pix_color_t color) {
  pix_display_t *display = _pix_bitmap_display(bitmap);
  _dev_sdl_ctx_t *ctx = _pix_display_context(display);

  // PIX_BLEND (bitmap->op's default - see pix_bitmap_t::op's own doc) lets
  // SDL's own GPU blending do the alpha-compositing math, rather than
  // reading back the destination pixel and blending it ourselves the way
  // the direct-memory formats (rgba32.c/rgb888.c/rgb565.c) have to.
  SDL_SetRenderDrawBlendMode(ctx->renderer, bitmap->op == PIX_BLEND
                                                ? SDL_BLENDMODE_BLEND
                                                : SDL_BLENDMODE_NONE);
  SDL_SetRenderDrawColor(ctx->renderer, pix_color_r(color), pix_color_g(color),
                         pix_color_b(color), pix_color_a(color));
  if (!SDL_RenderPoint(ctx->renderer, (float)point.x, (float)point.y)) {
    sys_debugf("sdl", "_dev_sdl_bitmap_set_pixel: SDL_RenderPoint failed: %s",
              SDL_GetError());
  }
}

// GPU-accelerated fill_rect for a bitmap _dev_sdl_lock() returned - only
// ever called while @p bitmap's display has ctx->texture set as the active
// render target (i.e. between a lock()/unlock() pair), so this draws
// straight onto it rather than the window - see _dev_sdl_lock()'s own doc.
static void _dev_sdl_bitmap_fill_rect(pix_bitmap_t *bitmap, pix_point_t origin,
                                      pix_size_t size, pix_color_t color) {
  pix_display_t *display = _pix_bitmap_display(bitmap);
  _dev_sdl_ctx_t *ctx = _pix_display_context(display);

  // See _dev_sdl_bitmap_set_pixel()'s own doc on PIX_BLEND vs PIX_SET here.
  SDL_SetRenderDrawBlendMode(ctx->renderer, bitmap->op == PIX_BLEND
                                                ? SDL_BLENDMODE_BLEND
                                                : SDL_BLENDMODE_NONE);
  SDL_SetRenderDrawColor(ctx->renderer, pix_color_r(color), pix_color_g(color),
                         pix_color_b(color), pix_color_a(color));

  SDL_FRect rect = {.x = (float)origin.x,
                    .y = (float)origin.y,
                    .w = (float)size.w,
                    .h = (float)size.h};
  if (!SDL_RenderFillRect(ctx->renderer, &rect)) {
    sys_debugf("sdl", "_dev_sdl_bitmap_fill_rect: SDL_RenderFillRect failed: %s",
              SDL_GetError());
  }
}

// GPU-accelerated draw_line for a bitmap _dev_sdl_lock() returned - see
// _dev_sdl_bitmap_fill_rect()'s own doc; same active-render-target
// requirement and PIX_BLEND/PIX_SET handling.
static void _dev_sdl_bitmap_draw_line(pix_bitmap_t *bitmap, pix_point_t a,
                                      pix_point_t b, pix_color_t color) {
  pix_display_t *display = _pix_bitmap_display(bitmap);
  _dev_sdl_ctx_t *ctx = _pix_display_context(display);

  SDL_SetRenderDrawBlendMode(ctx->renderer, bitmap->op == PIX_BLEND
                                                ? SDL_BLENDMODE_BLEND
                                                : SDL_BLENDMODE_NONE);
  SDL_SetRenderDrawColor(ctx->renderer, pix_color_r(color), pix_color_g(color),
                         pix_color_b(color), pix_color_a(color));
  if (!SDL_RenderLine(ctx->renderer, (float)a.x, (float)a.y, (float)b.x, (float)b.y)) {
    sys_debugf("sdl", "_dev_sdl_bitmap_draw_line: SDL_RenderLine failed: %s",
              SDL_GetError());
  }
}

// A blit within the display itself, which can't draw its texture onto itself:
// the source's rectangle copied into a texture of its own first, so overlapping
// is safe, then drawn back, blended for PIX_BLEND. The display texture's blend
// and scale modes, which presenting it uses, are put back.
static bool _dev_sdl_bitmap_blit_self(pix_bitmap_t *bitmap, _dev_sdl_ctx_t *ctx,
                                      pix_point_t origin, pix_point_t src_origin,
                                      pix_size_t size) {
  SDL_Texture *copy = SDL_CreateTexture(ctx->renderer, _dev_sdl_pixel_format(bitmap->fmt),
                                        SDL_TEXTUREACCESS_TARGET, size.w, size.h);
  if (copy == NULL) {
    sys_debugf("sdl", "_dev_sdl_bitmap_blit_self: SDL_CreateTexture failed: %s", SDL_GetError());
    return false;
  }
  SDL_BlendMode blend = SDL_BLENDMODE_NONE;
  SDL_ScaleMode scale = SDL_SCALEMODE_NEAREST;
  SDL_GetTextureBlendMode(ctx->texture, &blend);
  SDL_GetTextureScaleMode(ctx->texture, &scale);

  SDL_FRect from = {
      .x = (float)src_origin.x, .y = (float)src_origin.y, .w = (float)size.w, .h = (float)size.h};
  SDL_FRect rect = {
      .x = (float)origin.x, .y = (float)origin.y, .w = (float)size.w, .h = (float)size.h};
  bool ok = SDL_SetTextureBlendMode(ctx->texture, SDL_BLENDMODE_NONE) &&
            SDL_SetTextureScaleMode(ctx->texture, SDL_SCALEMODE_NEAREST) &&
            SDL_SetRenderTarget(ctx->renderer, copy) &&
            SDL_RenderTexture(ctx->renderer, ctx->texture, &from, NULL);
  // Back onto the display's texture whatever happened, as the draw goes on there
  ok = SDL_SetRenderTarget(ctx->renderer, ctx->texture) && ok;
  ok = ok &&
       SDL_SetTextureBlendMode(copy, bitmap->op == PIX_BLEND ? SDL_BLENDMODE_BLEND
                                                             : SDL_BLENDMODE_NONE) &&
       SDL_SetTextureScaleMode(copy, SDL_SCALEMODE_NEAREST) &&
       SDL_RenderTexture(ctx->renderer, copy, NULL, &rect);
  if (!ok) {
    sys_debugf("sdl", "_dev_sdl_bitmap_blit_self: %s", SDL_GetError());
  }
  SDL_SetTextureBlendMode(ctx->texture, blend);
  SDL_SetTextureScaleMode(ctx->texture, scale);
  SDL_DestroyTexture(copy);
  return ok;
}

// GPU-accelerated blit for a bitmap _dev_sdl_lock() returned - the source's
// rectangle, already clipped, uploaded into a texture of its own format and
// drawn onto ctx->texture, blended for PIX_BLEND, and pixel for pixel; or, from
// the display itself, see _dev_sdl_bitmap_blit_self(). A source with no memory,
// such as another display, or a format SDL has no match for,
// such as PIX_FMT_MONO, is left to pix_bitmap_blit().
static bool _dev_sdl_bitmap_blit(pix_bitmap_t *bitmap, pix_point_t origin,
                                 const pix_bitmap_t *src, pix_point_t src_origin,
                                 pix_size_t size) {
  pix_display_t *display = _pix_bitmap_display(bitmap);
  _dev_sdl_ctx_t *ctx = _pix_display_context(display);
  if (src == bitmap) {
    return _dev_sdl_bitmap_blit_self(bitmap, ctx, origin, src_origin, size);
  }
  SDL_PixelFormat format = _dev_sdl_pixel_format(src->fmt);
  if (src->data == NULL || src->ops != NULL || format == SDL_PIXELFORMAT_UNKNOWN) {
    return false;
  }

  SDL_Texture *texture =
      SDL_CreateTexture(ctx->renderer, format, SDL_TEXTUREACCESS_STATIC, size.w, size.h);
  if (texture == NULL) {
    sys_debugf("sdl", "_dev_sdl_bitmap_blit: SDL_CreateTexture failed: %s", SDL_GetError());
    return false;
  }
  const uint8_t *from = (const uint8_t *)src->data + (size_t)src_origin.y * src->stride +
                        (size_t)src_origin.x * SDL_BYTESPERPIXEL(format);
  SDL_FRect rect = {
      .x = (float)origin.x, .y = (float)origin.y, .w = (float)size.w, .h = (float)size.h};
  bool ok = SDL_UpdateTexture(texture, NULL, from, (int)src->stride) &&
            SDL_SetTextureBlendMode(texture, bitmap->op == PIX_BLEND ? SDL_BLENDMODE_BLEND
                                                                    : SDL_BLENDMODE_NONE) &&
            SDL_SetTextureScaleMode(texture, SDL_SCALEMODE_NEAREST) &&
            SDL_RenderTexture(ctx->renderer, texture, NULL, &rect);
  if (!ok) {
    sys_debugf("sdl", "_dev_sdl_bitmap_blit: %s", SDL_GetError());
  }
  SDL_DestroyTexture(texture);
  return ok;
}

// The texture for a PIX_FMT_MONO source: white, with each pixel's alpha from
// its bit. Made for the whole source and kept, so a font's glyphs are each one
// draw from the same texture; remade when another source is drawn.
static SDL_Texture *_dev_sdl_mono_texture(_dev_sdl_ctx_t *ctx, const pix_bitmap_t *src) {
  if (ctx->mono != NULL && ctx->mono_data == src->data && ctx->mono_stride == src->stride &&
      ctx->mono_size.w == src->size.w && ctx->mono_size.h == src->size.h) {
    return ctx->mono;
  }
  if (ctx->mono != NULL) {
    SDL_DestroyTexture(ctx->mono);
    ctx->mono = NULL;
    ctx->mono_data = NULL;
  }

  size_t n = (size_t)src->size.w * src->size.h;
  uint32_t *pixels = SDL_malloc(n * sizeof(uint32_t));
  if (pixels == NULL) {
    return NULL;
  }
  const uint8_t *data = src->data;
  for (uint32_t y = 0; y < src->size.h; y++) {
    const uint8_t *line = data + (size_t)y * src->stride;
    for (uint32_t x = 0; x < src->size.w; x++) {
      pixels[(size_t)y * src->size.w + x] =
          (line[x / 8] & (0x80 >> (x % 8))) != 0 ? 0xFFFFFFFFu : 0x00FFFFFFu;
    }
  }
  SDL_Texture *texture = SDL_CreateTexture(ctx->renderer, SDL_PIXELFORMAT_ARGB8888,
                                           SDL_TEXTUREACCESS_STATIC, src->size.w, src->size.h);
  if (texture != NULL &&
      (!SDL_UpdateTexture(texture, NULL, pixels, (int)(src->size.w * sizeof(uint32_t))) ||
       !SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND) ||
       !SDL_SetTextureScaleMode(texture, SDL_SCALEMODE_NEAREST))) {
    SDL_DestroyTexture(texture);
    texture = NULL;
  }
  SDL_free(pixels);
  if (texture == NULL) {
    sys_debugf("sdl", "_dev_sdl_mono_texture: %s", SDL_GetError());
    return NULL;
  }
  ctx->mono = texture;
  ctx->mono_data = src->data;
  ctx->mono_stride = src->stride;
  ctx->mono_size = src->size;
  return texture;
}

// GPU-accelerated blit_mono for a bitmap _dev_sdl_lock() returned - the
// source's cached texture (see _dev_sdl_mono_texture()), tinted with the color
// and blended, so set bits take the color and clear bits leave the target as
// it is. PIX_SET with a translucent color must write that alpha outright on set
// bits only, which blending can't, so it's left to pix_bitmap_blit_mono(), as
// is a source with no memory.
static bool _dev_sdl_bitmap_blit_mono(pix_bitmap_t *bitmap, pix_point_t origin,
                                      const pix_bitmap_t *src, pix_point_t src_origin,
                                      pix_size_t size, pix_color_t color) {
  pix_display_t *display = _pix_bitmap_display(bitmap);
  _dev_sdl_ctx_t *ctx = _pix_display_context(display);
  if (src->data == NULL || src->ops != NULL ||
      (bitmap->op == PIX_SET && pix_color_a(color) != 255)) {
    return false;
  }
  SDL_Texture *texture = _dev_sdl_mono_texture(ctx, src);
  if (texture == NULL) {
    return false;
  }

  SDL_FRect from = {
      .x = (float)src_origin.x, .y = (float)src_origin.y, .w = (float)size.w, .h = (float)size.h};
  SDL_FRect rect = {
      .x = (float)origin.x, .y = (float)origin.y, .w = (float)size.w, .h = (float)size.h};
  bool ok = SDL_SetTextureColorMod(texture, pix_color_r(color), pix_color_g(color),
                                   pix_color_b(color)) &&
            SDL_SetTextureAlphaMod(texture, pix_color_a(color)) &&
            SDL_RenderTexture(ctx->renderer, texture, &from, &rect);
  if (!ok) {
    sys_debugf("sdl", "_dev_sdl_bitmap_blit_mono: %s", SDL_GetError());
  }
  return ok;
}

// Makes ctx->texture the active render target, so draw calls made during
// the display's own draw callback (SDL_RenderFillRect() via
// _dev_sdl_bitmap_fill_rect(), for now) land on it rather than the window.
// SDL_TEXTUREACCESS_TARGET textures can't be SDL_LockTexture()'d at all -
// see _dev_sdl_create_texture()'s own doc - so display->bitmap.data/stride
// stay NULL/0 the whole time this display is locked, unlike a
// direct-memory backend's own lock(). display->bitmap.ops is set to
// _dev_sdl_bitmap_ops for the same reason: with no CPU pointer to fall
// back to, drawing only works through what that vtable actually covers.
static pix_bitmap_t *_dev_sdl_lock(pix_display_t *display) {
  _dev_sdl_ctx_t *ctx = _pix_display_context(display);
  if (!SDL_SetRenderTarget(ctx->renderer, ctx->texture)) {
    sys_debugf("sdl", "_dev_sdl_lock: SDL_SetRenderTarget failed: %s",
               SDL_GetError());
    return NULL;
  }
  display->bitmap.ops = &_dev_sdl_bitmap_ops;
  return &display->bitmap;
}

// Restores the window as the active render target, and presents the
// texture just drawn into to the window.
static void _dev_sdl_unlock(pix_display_t *display) {
  _dev_sdl_ctx_t *ctx = _pix_display_context(display);
  SDL_SetRenderTarget(ctx->renderer, NULL);
  display->bitmap.ops = NULL;

  // The texture keeps what's drawn into it, so presenting it all shows the
  // area which was drawn, with everything else as it was
  if (!SDL_RenderTexture(ctx->renderer, ctx->texture, NULL, NULL)) {
    sys_debugf("sdl", "_dev_sdl_unlock: SDL_RenderTexture failed: %s",
               SDL_GetError());
    return;
  }
  SDL_RenderPresent(ctx->renderer);
}

// Marks every SDL display whose window has an ID as changed all over, or every
// SDL display for an ID of 0, from the events of the queue they share
static void _dev_sdl_invalidate(SDL_WindowID window_id) {
  for (size_t i = 0; i < PIX_DISPLAY_POOL_CAPACITY; i++) {
    pix_display_t *display = &_pix_display_pool[i];
    if (display->ops != &_dev_sdl_ops) {
      continue;
    }
    _dev_sdl_ctx_t *ctx = _pix_display_context(display);
    if (ctx->window != NULL &&
        (window_id == 0 || SDL_GetWindowID(ctx->window) == window_id)) {
      pix_display_invalidate_all(display);
    }
  }
}

// Whether every SDL display's window is hidden
static bool _dev_sdl_all_hidden(void) {
  for (size_t i = 0; i < PIX_DISPLAY_POOL_CAPACITY; i++) {
    pix_display_t *display = &_pix_display_pool[i];
    if (display->ops != &_dev_sdl_ops) {
      continue;
    }
    _dev_sdl_ctx_t *ctx = _pix_display_context(display);
    if (ctx->window != NULL && (SDL_GetWindowFlags(ctx->window) & SDL_WINDOW_HIDDEN) == 0) {
      return false;
    }
  }
  return true;
}

// A window's close button, while there's a HID device to tell: SDL leaves it
// open, and the window is its display's, so it's hidden, and once they all
// are, that's a quit. Returns false if the quit couldn't be queued.
static bool _dev_sdl_close(SDL_WindowID window_id) {
  if (!_dev_sdl_hid_active()) {
    return true;
  }
  SDL_Window *window = SDL_GetWindowFromID(window_id);
  if (window != NULL) {
    SDL_HideWindow(window);
  }
  return !_dev_sdl_all_hidden() || _dev_sdl_hid_quit();
}

// Handles an event, and returns false if it has to be kept for later, as the
// HID device's events are full
static bool _dev_sdl_handle(const SDL_Event *event) {
  switch (event->type) {
  case SDL_EVENT_WINDOW_SHOWN:
    _dev_sdl_hid_shown();
    _dev_sdl_invalidate(event->window.windowID);
    return true;
  case SDL_EVENT_WINDOW_EXPOSED:
  case SDL_EVENT_WINDOW_RESTORED:
    _dev_sdl_invalidate(event->window.windowID);
    return true;
  case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
    return _dev_sdl_close(event->window.windowID);
  case SDL_EVENT_RENDER_TARGETS_RESET:
  case SDL_EVENT_RENDER_DEVICE_RESET:
    _dev_sdl_invalidate(0);
    return true;
  default:
    if (event->type >= SDL_EVENT_WINDOW_FIRST && event->type <= SDL_EVENT_WINDOW_LAST) {
      return true; // other windows' events
    }
    return _dev_sdl_hid_event(event);
  }
}

// SDL's events, which are shared by every SDL display and HID device: a
// window which was hidden or covered and is shown again is redrawn all over,
// as is every display when SDL has lost what its textures held, and the rest
// go to the HID device, if there's one. Each is looked at before it's taken,
// so one the HID device has no room for stays, with those after it, until
// the next poll. From pix_poll() and hid_poll(), on the thread SDL was
// started on.
void _dev_sdl_pump(void) {
  if (sys_atomic_get(&_dev_sdl_retain) == 0) {
    return; // SDL isn't started
  }
  SDL_PumpEvents();
  SDL_Event event;
  while (SDL_PeepEvents(&event, 1, SDL_PEEKEVENT, SDL_EVENT_FIRST, SDL_EVENT_LAST) == 1) {
    sys_debugf("sdl", "_dev_sdl_pump: SDL event received (type=%u)",
               (unsigned)event.type);
    if (!_dev_sdl_handle(&event)) {
      break;
    }
    SDL_PeepEvents(&event, 1, SDL_GETEVENT, SDL_EVENT_FIRST, SDL_EVENT_LAST);
  }
}

/**
 * @brief Poll SDL's events, for every SDL display, and report this one ready.
 * @param display The display to poll.
 * @return `true`, as pix_poll() decides whether it's changed.
 */
static bool _dev_sdl_poll(pix_display_t *display) {
  _dev_sdl_pump();

  // Always ready: pix_poll() decides whether it's changed, and how often
  (void)display;
  return true;
}

static void _dev_sdl_deinit(pix_display_t *display) {
  _dev_sdl_ctx_t *ctx = _pix_display_context(display);
  _dev_sdl_destroy_texture(ctx);
  if (ctx->window != NULL) {
    SDL_DestroyWindow(ctx->window);
  }

  // only tear the subsystem down once the last display using it has gone.
  if (sys_atomic_dec(&_dev_sdl_retain) == 0) {
    SDL_Quit();
  }
}

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

// See dev/sdl.h for the public doc.
pix_display_t *dev_sdl_init(const char *title, pix_size_t size,
                            pix_format_t format, dev_sdl_flags_t flags) {
  if (sys_atomic_inc(&_dev_sdl_retain) == 1) {
    if (!SDL_Init(SDL_INIT_VIDEO)) {
      sys_debugf("sdl", "dev_sdl_init: SDL_Init failed: %s", SDL_GetError());
      sys_atomic_dec(&_dev_sdl_retain);
      return NULL;
    }
  }

  pix_display_t *display = _pix_display_alloc(&_dev_sdl_ops, size, format);
  if (display == NULL) {
    sys_debugf("sdl", "dev_sdl_init: display pool exhausted");
    if (sys_atomic_dec(&_dev_sdl_retain) == 0) {
      SDL_Quit();
    }
    return NULL;
  }

  _dev_sdl_ctx_t *ctx = _pix_display_context(display);

  SDL_WindowFlags window_flags = 0;
  if (flags & dev_sdl_fullscreen) {
    window_flags |= SDL_WINDOW_FULLSCREEN;
  }
  if (flags & dev_sdl_borderless) {
    window_flags |= SDL_WINDOW_BORDERLESS;
  }
  if (flags & dev_sdl_hidden) {
    window_flags |= SDL_WINDOW_HIDDEN;
  }
  ctx->window = SDL_CreateWindow(title != NULL ? title : sys_env_name(), size.w,
                                 size.h, window_flags);
  if (ctx->window == NULL) {
    sys_debugf("sdl", "dev_sdl_init: SDL_CreateWindow failed: %s",
               SDL_GetError());
    _pix_display_free(display);
    if (sys_atomic_dec(&_dev_sdl_retain) == 0) {
      SDL_Quit();
    }
    return NULL;
  }

  if (flags & dev_sdl_centered) {
    SDL_SetWindowPosition(ctx->window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
  }

  if (!_dev_sdl_create_texture(display)) {
    SDL_DestroyWindow(ctx->window);
    _pix_display_free(display);
    if (sys_atomic_dec(&_dev_sdl_retain) == 0) {
      SDL_Quit();
    }
    return NULL;
  }

  // The display handle is fully wired: _dev_sdl_deinit() already destroys
  // the texture/renderer and window and tears the subsystem down correctly
  // once this (or any other SDL display) is freed.
  return display;
}

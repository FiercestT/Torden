#include "assets.h"
#include <SDL3/SDL_surface.h>
#include <ghostty/vt.h>
#include <limits.h>
#include <string.h>

// A malformed PNG can expand far beyond its declared dimensions. Allow
// 16 megapixels of 16-bit RGBA plus scanline overhead, even for scratch data.
static void *png_resize(void *ptr, size_t size)
{
    return size <= 144u * 1024 * 1024 ? SDL_realloc(ptr,size) : NULL;
}
#define STBI_MALLOC(n) png_resize(NULL,n)
#define STBI_REALLOC(p,n) png_resize(p,n)
#define STBI_FREE(p) SDL_free(p)
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STBI_MAX_DIMENSIONS 16384
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmaybe-uninitialized"
#endif
#include <stb_image.h>
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif

static bool decode(void *ctx, const GhosttyAllocator *allocator, const uint8_t *png,
                   size_t len, GhosttySysImage *out)
{
    (void)ctx;
    int w, h;
    if (!png || !len || len > INT_MAX || !stbi_info_from_memory(png,(int)len,&w,&h,NULL) ||
        (uint64_t)w * h > 16777216) return false;
    unsigned char *pixels = stbi_load_from_memory(png,(int)len,&w,&h,NULL,4);
    if (!pixels) return false;
    size_t bytes = (size_t)w*h*4;
    uint8_t *copy = ghostty_alloc(allocator,bytes);
    if (copy) memcpy(copy,pixels,bytes);
    stbi_image_free(pixels);
    if (!copy) return false;
    *out = (GhosttySysImage){(uint32_t)w,(uint32_t)h,copy,bytes};
    return true;
}

void images_init(void)
{
    ghostty_sys_set(GHOSTTY_SYS_OPT_DECODE_PNG,(const void *)decode);
}

SDL_Surface *read_icon(void)
{
    int w, h;
    unsigned char *pixels = stbi_load_from_memory(torden_icon.data,(int)torden_icon.length,&w,&h,NULL,4);
    if (!pixels) return NULL;
    SDL_Surface *surface = SDL_CreateSurface(w,h,SDL_PIXELFORMAT_RGBA32);
    if (surface) {
        for (int y=0; y<h; ++y)
            memcpy((uint8_t *)surface->pixels + y*surface->pitch,pixels + y*w*4,(size_t)w*4);
    }
    stbi_image_free(pixels);
    return surface;
}

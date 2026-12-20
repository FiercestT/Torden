#include "torden.h"

static SDL_Texture *image_texture(App *a, GhosttyKittyGraphics graphics, uint32_t id, uint64_t gen)
{
    Terminal *t = &a->term;
    Image *slot = t->cache;
    for (int i=0; i<MAX_IMAGES; ++i) {
        Image *entry = &t->cache[i];
        if (entry->texture && entry->id == id && entry->generation == gen) {
            entry->used = true;
            return entry->texture;
        }
        if (slot->texture && (!entry->texture || (slot->used && !entry->used))) slot = entry;
    }
    GhosttyKittyGraphicsImage image = ghostty_kitty_graphics_image(graphics,id);
    if (!image) return NULL;
    GhosttyString data = {0};
    uint32_t w = 0, h = 0;
    GhosttyKittyImageFormat fmt;
    ghostty_kitty_graphics_image_get(image,GHOSTTY_KITTY_GRAPHICS_IMAGE_DATA_WIDTH,&w);
    ghostty_kitty_graphics_image_get(image,GHOSTTY_KITTY_GRAPHICS_IMAGE_DATA_HEIGHT,&h);
    ghostty_kitty_graphics_image_get(image,GHOSTTY_KITTY_GRAPHICS_IMAGE_DATA_PIXELS,&data);
    if (!w || !h || !data.ptr ||
        ghostty_kitty_graphics_image_get(image,GHOSTTY_KITTY_GRAPHICS_IMAGE_DATA_FORMAT,&fmt)) return NULL;
    if (fmt != GHOSTTY_KITTY_IMAGE_FORMAT_RGB && fmt != GHOSTTY_KITTY_IMAGE_FORMAT_RGBA) return NULL;
    int bpp = fmt == GHOSTTY_KITTY_IMAGE_FORMAT_RGB ? 3 : 4;
    if (w > 16384 || h > 16384 || data.len != (size_t)w*h*bpp) return NULL;
    SDL_Texture *tex = SDL_CreateTexture(a->renderer,
        bpp == 3 ? SDL_PIXELFORMAT_RGB24 : SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC,w,h);
    if (!tex) return NULL;
    if (!SDL_SetTextureBlendMode(tex,SDL_BLENDMODE_BLEND) ||
        !SDL_UpdateTexture(tex,NULL,data.ptr,(int)w*bpp)) {
        SDL_DestroyTexture(tex);
        return NULL;
    }
    if (slot->texture) SDL_DestroyTexture(slot->texture);
    *slot = (Image){id,true,gen,tex};
    return tex;
}

typedef struct {
    uint32_t id;
    uint64_t generation;
    GhosttyImageLayer layer;
    int32_t z;
    SDL_FRect src, dst;
} Placement;

struct Placements {
    GhosttyKittyGraphics graphics;
    int next, count;
    Placement items[];
};

static int compare_z(const void *x, const void *y)
{
    const Placement *a = x, *b = y;
    if (a->layer != b->layer) return a->layer < b->layer ? -1 : 1;
    return (a->z > b->z) - (a->z < b->z);
}

// Read the visible placements once. The three drawing passes consume
// consecutive ranges of this list, in layer and z-index order.
Placements *image_placements(App *a)
{
    Terminal *t = &a->term;
    if (ghostty_render_state_get(t->state,GHOSTTY_RENDER_STATE_DATA_IMAGE_ITERATOR,&t->images)) return NULL;
    Placements *list = NULL;
    int count = 0, capacity = 0;
    int layers[3] = {0};
    while (ghostty_render_state_image_iterator_next(t->images)) {
        Placement p = {0};
        int32_t col, row;
        uint32_t ox, oy, w, h, sx, sy, sw, sh;
#define FIELD(key) GHOSTTY_RENDER_STATE_IMAGE_DATA_##key
        static const GhosttyRenderStateImageData keys[] = {
            FIELD(IMAGE_ID),FIELD(IMAGE_GENERATION),FIELD(LAYER),FIELD(Z),FIELD(VIEWPORT_COL),FIELD(VIEWPORT_ROW),
            FIELD(CELL_OFFSET_X),FIELD(CELL_OFFSET_Y),FIELD(PIXEL_WIDTH),FIELD(PIXEL_HEIGHT),
            FIELD(SOURCE_X),FIELD(SOURCE_Y),FIELD(SOURCE_WIDTH),FIELD(SOURCE_HEIGHT)
        };
#undef FIELD
        void *values[] = {&p.id,&p.generation,&p.layer,&p.z,&col,&row,&ox,&oy,&w,&h,&sx,&sy,&sw,&sh};
        if (ghostty_render_state_image_get_multi(t->images,COUNT(keys),keys,values,NULL)) continue;
        // A tiny image may have many placements. Bound each layer separately.
        if ((unsigned)p.layer >= COUNT(layers) || layers[p.layer] >= 4096) continue;
        if (!w || !h || w > 65535 || h > 65535 || (uint64_t)w*h > 33554432) continue;
        p.src = (SDL_FRect){(float)sx,(float)sy,(float)sw,(float)sh};
        p.dst = (SDL_FRect){t->x + (float)col*a->fonts.cw + ox, t->y + (float)row*a->fonts.ch + oy,
                           (float)w,(float)h};
        if (count == capacity) {
            capacity = capacity ? capacity * 2 : 8;
            Placements *more = SDL_realloc(list,sizeof(*list) + capacity*sizeof(p));
            if (!more) break;
            list = more;
        }
        ++layers[p.layer];
        list->items[count++] = p;
    }
    if (!list) return NULL;
    if (ghostty_terminal_get(t->vt,GHOSTTY_TERMINAL_DATA_KITTY_GRAPHICS,&list->graphics) || !list->graphics) {
        SDL_free(list);
        return NULL;
    }
    list->next = 0;
    list->count = count;
    if (count > 1) qsort(list->items,count,sizeof(Placement),compare_z);
    return list;
}

void draw_images(App *a, Placements *list, GhosttyImageLayer layer)
{
    while (list->next < list->count && list->items[list->next].layer == layer) {
        Placement *p = &list->items[list->next++];
        SDL_Texture *tex = image_texture(a,list->graphics,p->id,p->generation);
        if (tex) SDL_RenderTexture(a->renderer,tex,&p->src,&p->dst);
    }
}

// Retain only textures drawn in this frame. Passing no list drops them all.
void images_finish(Terminal *t, Placements *list)
{
    if (!list && !t->had_images) return;
    t->had_images = list != NULL;
    for (int i=0; i<MAX_IMAGES; ++i) {
        Image *entry = &t->cache[i];
        if (entry->used) entry->used = false;
        else if (entry->texture) {
            SDL_DestroyTexture(entry->texture);
            entry->texture = NULL;
        }
    }
    SDL_free(list);
}

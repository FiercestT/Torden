#include "torden.h"

static fj_surface *image_texture(App *a, GhosttyKittyGraphics graphics, uint32_t id, uint64_t gen)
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
    fj_surface *tex = fj_surface_new((int)w,(int)h);
    if (!tex) return NULL;
    for (uint32_t i=0; i<w*h; ++i) {
        const uint8_t *p = data.ptr + (size_t)i*bpp;
        uint32_t alpha = bpp == 4 ? p[3] : 255;
        tex->pixels[i] = (alpha<<24) | p[0]<<16 | p[1]<<8 | p[2];
    }
    if (slot->texture) fj_surface_free(slot->texture);
    *slot = (Image){id,true,gen,tex};
    return tex;
}

typedef struct {
    uint32_t id;
    uint64_t generation;
    GhosttyImageLayer layer;
    int32_t z;
    fj_rect src, dst;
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
        int64_t x = t->x + (int64_t)col*a->fonts.cw + ox;
        int64_t y = t->y + (int64_t)row*a->fonts.ch + oy;
        if (x >= a->width || y >= a->height || x+w <= 0 || y+h <= 0 ||
            sx > 16384 || sy > 16384 || sw > 16384 || sh > 16384) continue;
        p.src = (fj_rect){(int)sx,(int)sy,(int)sw,(int)sh};
        p.dst = (fj_rect){(int)x,(int)y,(int)w,(int)h};
        if (count == capacity) {
            capacity = capacity ? capacity * 2 : 8;
            Placements *more = realloc(list,sizeof(*list) + capacity*sizeof(p));
            if (!more) break;
            list = more;
        }
        ++layers[p.layer];
        list->items[count++] = p;
    }
    if (!list) return NULL;
    if (ghostty_terminal_get(t->vt,GHOSTTY_TERMINAL_DATA_KITTY_GRAPHICS,&list->graphics) || !list->graphics) {
        free(list);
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
        fj_surface *tex = image_texture(a,list->graphics,p->id,p->generation);
        if (tex) fj_blit(a->canvas,p->dst,tex,&p->src,0xffffff,FJ_LINEAR);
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
            fj_surface_free(entry->texture);
            entry->texture = NULL;
        }
    }
    free(list);
}

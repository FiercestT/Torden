#include "torden.h"
#include FT_SYNTHESIS_H

#define CACHE_BYTES (4u * 1024 * 1024)

typedef struct {
    Uint32 index;
    int x, y, end;
    Uint16 cluster;
    bool fallback;
} Position;

// A layout owns the positions and UTF-8 key in one allocation. Only scaled
// spans and the renderer fallback need a texture. Glyphs can be evicted
// independently without invalidating the positions.
struct Layout {
    Face *font;
    uint64_t used;
    SDL_Texture *texture;
    int w, h, left, top;
    unsigned count, length;
    bool color;
    Position glyphs[];
};

static void discard(Fonts *f, Layout *run)
{
    if (run && run->texture) {
        f->texture_bytes -= (size_t)run->texture->w * run->texture->h * 4;
        SDL_DestroyTexture(run->texture);
    }
    SDL_free(run);
}

static void clear_bitmaps(Fonts *f)
{
    for (int i=0; i<COUNT(f->bitmaps); ++i)
        for (int j=0; j<COUNT(f->bitmaps[i]); ++j) SDL_free(f->bitmaps[i][j].pixels);
    memset(f->bitmaps,0,sizeof(f->bitmaps));
    f->bitmap_bytes = 0;
}

void text_cache_clear(Fonts *f)
{
    clear_bitmaps(f);
    for (int i=0; i<COUNT(f->layouts); ++i)
        for (int j=0; j<COUNT(f->layouts[i]); ++j) discard(f,f->layouts[i][j]);
    memset(f->layouts,0,sizeof(f->layouts));
    discard(f,f->long_run);
    f->long_run = NULL;
}

// FreeType reuses its slot on every load. Keep just one coverage byte per
// pixel, except for intrinsic color glyphs (premultiplied BGRA).
static GlyphImage *bitmap(Fonts *f, Face *font, Uint32 index)
{
    // Common letters and digits can have glyph indices exactly 256 apart.
    // Let them coexist, including the same glyph in different styles.
    unsigned key = (index * 2654435761u >> 27) ^ ((unsigned)(uintptr_t)font >> 4);
    GlyphImage *bucket = f->bitmaps[key % COUNT(f->bitmaps)];
    GlyphImage *g = bucket;
    for (int i=0; i<COUNT(f->bitmaps[0]); ++i) {
        GlyphImage *item = &bucket[i];
        if (item->font == font && item->index == index) {
            item->used = ++f->use;
            return item;
        }
        if (item->used < g->used) g = item;
    }
    FT_GlyphSlot slot = font->ft->glyph;
    if (FT_Load_Glyph(font->ft,index,FT_LOAD_COLOR)) return NULL;
    if (font->synthetic & 2) FT_GlyphSlot_Oblique(slot);
    if (font->synthetic & 1) FT_GlyphSlot_Embolden(slot);
    if (slot->format != FT_GLYPH_FORMAT_BITMAP && FT_Render_Glyph(slot,FT_RENDER_MODE_NORMAL)) return NULL;
    FT_Bitmap *b = &slot->bitmap;
    if (b->width > 16384 || b->rows > 16384) return NULL;
    int w = (int)b->width, h = (int)b->rows;
    bool color = b->pixel_mode == FT_PIXEL_MODE_BGRA;
    int pitch = w * (color ? 4 : 1);
    size_t size = (size_t)pitch * h;
    if (size > CACHE_BYTES) return NULL;
    // Large color strikes can exhaust the pixel budget before the slots.
    if (f->bitmap_bytes + size > CACHE_BYTES) clear_bitmaps(f);
    Uint8 *pixels = size ? SDL_malloc(size) : NULL;
    if (size && !pixels) return NULL;
    for (int y=0; size && y<h; ++y) {
        const Uint8 *src = b->buffer + (ptrdiff_t)y*b->pitch;
        Uint8 *dst = pixels + y*pitch;
        if (color || b->pixel_mode == FT_PIXEL_MODE_GRAY) memcpy(dst,src,pitch);
        else {
            int bits = b->pixel_mode == FT_PIXEL_MODE_GRAY4 ? 4 : b->pixel_mode == FT_PIXEL_MODE_GRAY2 ? 2 : 1;
            int mask = (1<<bits)-1;
            for (int x=0; x<w; ++x)
                dst[x] = (Uint8)(((src[x*bits/8] >> (8-bits-x*bits%8)) & mask)*255/mask);
        }
    }
    f->bitmap_bytes -= (size_t)g->w*g->h*(g->color ? 4 : 1);
    f->bitmap_bytes += size;
    SDL_free(g->pixels);
    *g = (GlyphImage){font,++f->use,index,slot->bitmap_left,slot->bitmap_top,w,h,color,pixels};
    return g;
}

static Layout *shape(Fonts *f, Face *font, const char *s, unsigned len)
{
    // Keep required substitutions and mark positioning in both modes.
    static const hb_feature_t off[] = {
        {HB_TAG('c','a','l','t'),0,0,UINT32_MAX}, {HB_TAG('l','i','g','a'),0,0,UINT32_MAX},
        {HB_TAG('c','l','i','g'),0,0,UINT32_MAX}, {HB_TAG('d','l','i','g'),0,0,UINT32_MAX},
        {HB_TAG('h','l','i','g'),0,0,UINT32_MAX}
    };
    hb_buffer_t *buf = f->buffer;
    hb_buffer_reset(buf);
    hb_buffer_add_utf8(buf,s,(int)len,0,-1);
    hb_buffer_guess_segment_properties(buf);
    hb_shape(font->hb,buf,off,font->ligatures ? 0 : COUNT(off));
    unsigned n;
    hb_glyph_info_t *info = hb_buffer_get_glyph_infos(buf,&n);
    hb_glyph_position_t *pos = hb_buffer_get_glyph_positions(buf,NULL);
    if (!n || n > 16384 || !hb_buffer_allocation_successful(buf)) return NULL;
    Layout *run = SDL_malloc(sizeof(*run) + n*sizeof(Position) + len);
    if (!run) return NULL;
    *run = (Layout){.font=font,.count=n,.length=len,.h=font->height};
    memcpy(run->glyphs+n,s,len);
    int64_t pen = 0;
    for (unsigned i=0; i<n; ++i) {
        Face *face = font;
        Uint32 id = info[i].codepoint, cluster = info[i].cluster;
        int advance = pos[i].x_advance;
        // The terminal already groups graphemes by face. UI strings can
        // contain individual characters missing from the selected family.
        if (!id && font == &f->ui && f->ui_fallback.ft && cluster < len) {
            const char *p = s+cluster;
            size_t left = len-cluster;
            id = FT_Get_Char_Index(f->ui_fallback.ft,SDL_StepUTF8(&p,&left));
            if (id) {
                face = &f->ui_fallback;
                advance = hb_font_get_glyph_h_advance(face->hb,id);
            }
        }
        int x = (int)((pen+pos[i].x_offset) >> 6);
        int y = font->ascent - (int)(((int64_t)pos[i].y_offset+63) >> 6);
        pen += advance;
        if (pen < -64*1024*1024 || pen > 64*1024*1024) { SDL_free(run); return NULL; }
        GlyphImage *g = bitmap(f,face,id);
        if (!g && id) {
            // An unsupported glyph format must not hide the rest of the row.
            id = 0;
            g = bitmap(f,face,id);
        }
        if (!g) { SDL_free(run); return NULL; }
        x += g->left;
        y -= g->top;
        run->left = SDL_min(run->left,x);
        run->top = SDL_min(run->top,y);
        run->w = SDL_max(run->w,x+g->w);
        run->h = SDL_max(run->h,y+g->h);
        run->color |= g->color;
        run->glyphs[i] = (Position){id,x,y,SDL_max(run->w,(int)(pen>>6))-run->left,
                                    (Uint16)cluster,face != font};
    }
    run->w = SDL_max(run->w,(int)(pen>>6))-run->left;
    run->h -= run->top;
    return run;
}

static Layout *layout(Fonts *f, Face *font, const char *s, size_t len)
{
    if (!len || len > 4096 || !font || !font->ft) return NULL;
    Layout **slot = &f->long_run;
    if (len <= 128) {
        Uint32 hash = SDL_crc32((Uint32)((uintptr_t)font >> 4),s,len);
        Layout **bucket = f->layouts[hash % COUNT(f->layouts)];
        slot = bucket;
        // Keep more short spans (numbers, syntax tokens) than entire rows.
        int ways = len > 64 ? 1 : len > 32 ? 2 : len > 16 ? 4 : COUNT(f->layouts[0]);
        for (int i=0; i<ways; ++i) {
            Layout *item = bucket[i];
            if (!item) { slot = &bucket[i]; break; }
            if (item->length == len && item->font == font && !memcmp(item->glyphs+item->count,s,len)) {
                item->used = ++f->use;
                return item;
            }
            if (item->used < (*slot)->used) slot = &bucket[i];
        }
    }
    discard(f,*slot);
    *slot = shape(f,font,s,(unsigned)len);
    if (*slot) (*slot)->used = ++f->use;
    return *slot;
}

// Match SDL's separate /255 rounding. Keep the destination opaque on both
// XRGB and ARGB surfaces, including where a mark overlaps previous ink.
static Uint32 over(Uint32 ink, Uint32 bg, unsigned alpha)
{
    unsigned inv = 255-alpha;
    unsigned r = ((ink >> 16) & 255)*alpha/255 + ((bg >> 16) & 255)*inv/255;
    unsigned g = ((ink >> 8) & 255)*alpha/255 + ((bg >> 8) & 255)*inv/255;
    unsigned b = (ink & 255)*alpha/255 + (bg & 255)*inv/255;
    return 0xff000000u | (r << 16) | (g << 8) | b;
}

static const Uint32 *shades(Fonts *f, Uint32 ink, Uint32 paper)
{
    Uint32 *ramp = f->shades[((ink ^ paper)*2654435761u) >> 28];
    if (ramp[0] != (paper|0xff000000u) || ramp[255] != (ink|0xff000000u))
        for (unsigned i=0; i<256; ++i) ramp[i] = over(ink,paper,i);
    return ramp;
}

// A null ramp builds a transparent span for SDL scaling or compositing.
static void paint(Fonts *f, Layout *run, SDL_Surface *dst, SDL_Rect clip, int x, int y, const Uint32 *ramp)
{
    for (unsigned i=0; i<run->count; ++i) {
        Position *p = &run->glyphs[i];
        GlyphImage *g = bitmap(f,p->fallback ? &f->ui_fallback : run->font,p->index);
        if (!g || !g->pixels) continue;
        SDL_Rect box = {x+p->x,y+p->y,g->w,g->h}, area = box;
        if ((box.x < clip.x || box.y < clip.y || box.x+box.w > clip.x+clip.w || box.y+box.h > clip.y+clip.h)
            && !SDL_GetRectIntersection(&box,&clip,&area)) continue;
        for (int j=0; j<area.h; ++j) {
            int offset = (area.y+j-box.y)*g->w + area.x-box.x;
            const Uint8 *src = g->pixels+offset;
            Uint32 *d = (Uint32 *)((Uint8 *)dst->pixels+(size_t)(area.y+j)*dst->pitch)+area.x;
            if (g->color) {
                // FreeType uses premultiplied alpha; SDL textures use straight alpha.
                for (int k=0; k<area.w; ++k) {
                    const Uint8 *b = g->pixels+4*(offset+k);
                    unsigned a = b[3];
                    if (a) d[k] = (a<<24) | (b[2]*255/a<<16) | (b[1]*255/a<<8) | (b[0]*255/a);
                }
            } else if (!ramp) {
                for (int k=0; k<area.w; ++k) d[k] |= ((Uint32)src[k]<<24) | 0xffffff;
            } else {
                for (int k=0; k<area.w; ++k)
                    d[k] = (d[k]|0xff000000u) == ramp[0] ? ramp[src[k]] : over(ramp[255],d[k],src[k]);
            }
        }
    }
}

// Center symbols and the wordmark on the visible ink, independent of the
// face's ascender and line gap.
static SDL_Texture *texture(App *a, Layout *run, int *crop)
{
    if (run->w <= 0 || (size_t)run->w*run->h > 16*1024*1024) return NULL;
    SDL_Surface *s = SDL_CreateSurface(run->w,run->h,SDL_PIXELFORMAT_ARGB8888);
    if (!s) return NULL;
    SDL_Rect box = {0,0,s->w,s->h};
    paint(&a->fonts,run,s,box,-run->left,-run->top,NULL);
    if (crop) {
        int left = s->w, top = s->h, right = -1, bottom = -1;
        for (int y=0; y<s->h; ++y) {
            Uint32 *row = (Uint32 *)((Uint8 *)s->pixels+y*s->pitch);
            for (int x=0; x<s->w; ++x) if ((row[x] >> 24) > 10) {
                left = SDL_min(left,x);
                top = SDL_min(top,y);
                right = SDL_max(right,x);
                bottom = SDL_max(bottom,y);
            }
        }
        if (right >= left) box = (SDL_Rect){left,top,right-left+1,bottom-top+1};
        *crop = box.y;
    }
    SDL_Surface *view = crop ? SDL_CreateSurfaceFrom(box.w,box.h,s->format,
        (Uint8 *)s->pixels+box.y*s->pitch+box.x*4,s->pitch) : s;
    SDL_Texture *tex = view ? SDL_CreateTextureFromSurface(a->renderer,view) : NULL;
    if (view != s) SDL_DestroySurface(view);
    SDL_DestroySurface(s);
    return tex;
}

static void draw_run(App *a, Layout *run, SDL_Rect bounds, Uint32 c, bool symbol)
{
    if (!run) return;
    int top;
    SDL_Texture *tex = run->texture;
    if (!tex) {
        tex = texture(a,run,symbol ? &top : NULL);
        if (!tex) return;
        size_t bytes = (size_t)tex->w*tex->h*4;
        if (a->fonts.texture_bytes+bytes <= CACHE_BYTES) {
            a->fonts.texture_bytes += bytes;
            run->texture = tex;
        }
    }
    int w = SDL_min(tex->w,bounds.w), h = SDL_min(tex->h,bounds.h);
    if (symbol) {
        float scale = SDL_min((float)w/tex->w,(float)h/tex->h);
        w = SDL_max(1,(int)SDL_roundf(tex->w*scale));
        h = SDL_max(1,(int)SDL_roundf(tex->h*scale));
        bounds.x += (bounds.w-w)/2;
    }
    SDL_FRect dest = {(float)bounds.x,(float)(bounds.y+(bounds.h-h)/2),(float)w,(float)h};
    if (!run->color) SDL_SetTextureColorMod(tex,(Uint8)(c>>16),(Uint8)(c>>8),(Uint8)c);
    SDL_RenderTexture(a->renderer,tex,NULL,&dest);
    if (!run->texture) SDL_DestroyTexture(tex);
}

void grid_text(App *a, Face *font, const char *s, size_t len, SDL_Rect cells,
               Uint32 c, Uint32 paper, bool symbol)
{
    Layout *run = layout(&a->fonts,font,s,len);
    if (!run) return;
    if (!symbol && run->w <= cells.w) {
        if (a->fonts.proportional) cells.x += (cells.w-run->w)/2;
        cells.y += (cells.h-font->height)/2;
        cells.h = run->h;
        SDL_Rect clip;
        if (a->canvas && !run->color && SDL_GetRenderClipRect(a->renderer,&clip) && SDL_FlushRenderer(a->renderer)) {
            paint(&a->fonts,run,a->canvas,clip,cells.x-run->left,cells.y-run->top,shades(&a->fonts,c,paper));
            return;
        }
    }
    draw_run(a,run,cells,c,symbol);
}

void make_wordmark(App *a, Face *font)
{
    static const char wordmark[] = "Torden";
    Layout *run = shape(&a->fonts,font,wordmark,sizeof(wordmark)-1);
    int top = 0;
    if (a->wordmark) SDL_DestroyTexture(a->wordmark);
    a->wordmark = run ? texture(a,run,&top) : NULL;
    if (a->wordmark)
        a->fonts.title_baseline = (px(a,HEADER_HEIGHT)-a->wordmark->h)/2 + font->ascent-run->top-top;
    SDL_free(run);
    clear_bitmaps(&a->fonts); // The temporary title face is about to close.
}

static Layout *ui_layout(App *a, const char *s, size_t len)
{
    return layout(&a->fonts,&a->fonts.ui,s,len);
}

int text_width(App *a, const char *s)
{
    Layout *run = ui_layout(a,s,strlen(s));
    return run ? run->w : 0;
}

static void label(App *a, Layout *run, int x, int y, Uint32 c)
{
    if (run) draw_run(a,run,(SDL_Rect){x,y,run->w,run->h},c,false);
}

void ui_text(App *a, const char *s, int x, int center_y, Uint32 c)
{
    label(a,ui_layout(a,s,strlen(s)),x,center_y-a->fonts.ui.height/2,c);
}

void clipped_text(App *a, const char *s, int x, SDL_Rect bounds, Uint32 c, bool header)
{
    int available = bounds.x + bounds.w - x;
    if (available <= 0) return;
    int dots = text_width(a,"…");
    Layout *run = ui_layout(a,s,strlen(s));
    if (!run) return;
    bool clipped = run->w > available;
    if (clipped) {
        size_t length = 0;
        // HarfBuzz returns byte offsets in visual order. Keep a whole
        // logical prefix, also when the first character is on the right.
        bool rtl = run->glyphs[0].cluster > run->glyphs[run->count-1].cluster;
        for (unsigned j=0; j<run->count; ++j) {
            unsigned i = rtl ? run->count-1-j : j;
            int width = rtl ? run->w - (i ? run->glyphs[i-1].end : 0) : run->glyphs[i].end;
            if (width > available-dots) { length = run->glyphs[i].cluster; break; }
        }
        run = ui_layout(a,s,length);
    }
    int y = header && a->wordmark ? a->fonts.title_baseline - a->fonts.ui.ascent
                                  : bounds.y + bounds.h/2 - a->fonts.ui.height/2;
    SDL_SetRenderClipRect(a->renderer,&bounds);
    label(a,run,x,y+(header && run ? run->top : 0),c);
    if (clipped) {
        if (run) x += run->w;
        label(a,ui_layout(a,"…",strlen("…")),x,y,c);
    }
    SDL_SetRenderClipRect(a->renderer,NULL);
}

#include "torden.h"
#include FT_SYNTHESIS_H

#define CACHE_BYTES (4u * 1024 * 1024)

typedef struct {
    uint32_t index;
    int x, y, end;
    uint16_t cluster;
    bool fallback;
} Position;

// A layout owns the positions and UTF-8 key in one allocation. Only scaled
// spans and the renderer fallback need a texture. Glyphs can be evicted
// independently without invalidating the positions.
struct Layout {
    Face *font;
    uint64_t used;
    fj_surface *texture;
    int w, h, left, top;
    unsigned count, length;
    bool color, overlap;
    Position glyphs[];
};

static void discard(Fonts *f, Layout *run)
{
    if (run && run->texture) {
        f->texture_bytes -= (size_t)run->texture->w * run->texture->h * 4;
        fj_surface_free(run->texture);
    }
    free(run);
}

static void clear_bitmaps(Fonts *f)
{
    for (int i=0; i<COUNT(f->bitmaps); ++i)
        for (int j=0; j<COUNT(f->bitmaps[i]); ++j) free(f->bitmaps[i][j].pixels);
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
static GlyphImage *bitmap(Fonts *f, Face *font, uint32_t index)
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
    uint8_t *pixels = size ? malloc(size) : NULL;
    if (size && !pixels) return NULL;
    for (int y=0; size && y<h; ++y) {
        const uint8_t *src = b->buffer + (ptrdiff_t)y*b->pitch;
        uint8_t *dst = pixels + y*pitch;
        if (color || b->pixel_mode == FT_PIXEL_MODE_GRAY) memcpy(dst,src,pitch);
        else {
            int bits = b->pixel_mode == FT_PIXEL_MODE_GRAY4 ? 4 : b->pixel_mode == FT_PIXEL_MODE_GRAY2 ? 2 : 1;
            int mask = (1<<bits)-1;
            for (int x=0; x<w; ++x)
                dst[x] = (uint8_t)(((src[x*bits/8] >> (8-bits-x*bits%8)) & mask)*255/mask);
        }
    }
    f->bitmap_bytes -= (size_t)g->w*g->h*(g->color ? 4 : 1);
    f->bitmap_bytes += size;
    free(g->pixels);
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
    Layout *run = malloc(sizeof(*run) + n*sizeof(Position) + len);
    if (!run) return NULL;
    *run = (Layout){.font=font,.count=n,.length=len,.h=font->height};
    memcpy(run->glyphs+n,s,len);
    int64_t pen = 0;
    for (unsigned i=0; i<n; ++i) {
        Face *face = font;
        uint32_t id = info[i].codepoint, cluster = info[i].cluster;
        int advance = pos[i].x_advance;
        // The terminal already groups graphemes by face. UI strings can
        // contain individual characters missing from the selected family.
        if (!id && font == &f->ui && f->ui_fallback.ft && cluster < len) {
            const char *p = s+cluster;
            size_t left = len-cluster;
            id = FT_Get_Char_Index(f->ui_fallback.ft,fj_utf8_next(&p,&left));
            if (id) {
                face = &f->ui_fallback;
                advance = hb_font_get_glyph_h_advance(face->hb,id);
            }
        }
        int x = (int)((pen+pos[i].x_offset) >> 6);
        int y = font->ascent - (int)(((int64_t)pos[i].y_offset+63) >> 6);
        pen += advance;
        if (pen < -64*1024*1024 || pen > 64*1024*1024) { free(run); return NULL; }
        GlyphImage *g = bitmap(f,face,id);
        if (!g && id) {
            // An unsupported glyph format must not hide the rest of the row.
            id = 0;
            g = bitmap(f,face,id);
        }
        if (!g) { free(run); return NULL; }
        x += g->left;
        y -= g->top;
        if (i && x < run->w) run->overlap = true;
        run->left = MIN(run->left,x);
        run->top = MIN(run->top,y);
        run->w = MAX(run->w,x+g->w);
        run->h = MAX(run->h,y+g->h);
        run->color |= g->color;
        run->glyphs[i] = (Position){id,x,y,MAX(run->w,(int)(pen>>6))-run->left,
                                    (uint16_t)cluster,face != font};
    }
    run->w = MAX(run->w,(int)(pen>>6))-run->left;
    run->h -= run->top;
    return run;
}

static Layout *layout(Fonts *f, Face *font, const char *s, size_t len)
{
    if (!len || len > 4096 || !font || !font->ft) return NULL;
    Layout **slot = &f->long_run;
    if (len <= 128) {
        uint32_t hash = (uint32_t)((uintptr_t)font >> 4) ^ 2166136261u;
        for (size_t i=0; i<len; ++i) hash = (hash ^ (unsigned char)s[i])*16777619u;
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

// Keep the destination opaque, including where a mark overlaps previous ink.
static uint32_t over(uint32_t ink, uint32_t bg, unsigned alpha)
{
    unsigned inv = 255-alpha;
    unsigned r = ((ink >> 16) & 255)*alpha/255 + ((bg >> 16) & 255)*inv/255;
    unsigned g = ((ink >> 8) & 255)*alpha/255 + ((bg >> 8) & 255)*inv/255;
    unsigned b = (ink & 255)*alpha/255 + (bg & 255)*inv/255;
    return 0xff000000u | (r << 16) | (g << 8) | b;
}

static const uint32_t *shades(Fonts *f, uint32_t ink, uint32_t paper)
{
    uint32_t *ramp = f->shades[((ink ^ paper)*2654435761u) >> 28];
    if (ramp[0] != (paper|0xff000000u) || ramp[255] != (ink|0xff000000u))
        for (unsigned i=0; i<256; ++i) ramp[i] = over(ink,paper,i);
    return ramp;
}

// A null ramp builds a transparent span for scaling or compositing.
static void paint(Fonts *f, Layout *run, fj_surface *dst, fj_rect clip, int x, int y,
                  const uint32_t *ramp, bool solid)
{
    for (unsigned i=0; i<run->count; ++i) {
        Position *p = &run->glyphs[i];
        GlyphImage *g = bitmap(f,p->fallback ? &f->ui_fallback : run->font,p->index);
        if (!g || !g->pixels) continue;
        fj_rect box = {x+p->x,y+p->y,g->w,g->h}, area = box;
        if ((box.x < clip.x || box.y < clip.y || box.x+box.w > clip.x+clip.w || box.y+box.h > clip.y+clip.h)
            && !fj_intersect(box,clip,&area)) continue;
        for (int j=0; j<area.h; ++j) {
            int offset = (area.y+j-box.y)*g->w + area.x-box.x;
            const uint8_t *src = g->pixels+offset;
            uint32_t *d = (uint32_t *)((uint8_t *)dst->pixels+(size_t)(area.y+j)*dst->pitch)+area.x;
            if (g->color) {
                // FreeType uses premultiplied alpha; Fjord images use straight alpha.
                for (int k=0; k<area.w; ++k) {
                    const uint8_t *b = g->pixels+4*(offset+k);
                    unsigned a = b[3];
                    if (a) d[k] = (a<<24) | (b[2]*255/a<<16) | (b[1]*255/a<<8) | (b[0]*255/a);
                }
            } else if (!ramp) {
                for (int k=0; k<area.w; ++k) d[k] |= ((uint32_t)src[k]<<24) | 0xffffff;
            } else if (solid) {
                // Common glyph masks fit into one or two groups of eight.
                int k = 0;
                for (; k+8<=area.w; k+=8)
                    for (int lane=0; lane<8; ++lane) d[k+lane] = ramp[src[k+lane]];
                for (; k<area.w; ++k) d[k] = ramp[src[k]];
            } else {
                for (int k=0; k<area.w; ++k)
                    d[k] = (d[k]|0xff000000u) == ramp[0] ? ramp[src[k]] : over(ramp[255],d[k],src[k]);
            }
        }
    }
}

// Center symbols and the wordmark on the visible ink, independent of the
// face's ascender and line gap.
static fj_surface *texture(App *a, Layout *run, int *crop)
{
    if (run->w <= 0 || (size_t)run->w*run->h > 16*1024*1024) return NULL;
    fj_surface *s = fj_surface_new(run->w,run->h);
    if (!s) return NULL;
    fj_rect box = {0,0,s->w,s->h};
    paint(&a->fonts,run,s,box,-run->left,-run->top,NULL,false);
    if (crop) {
        int left = s->w, top = s->h, right = -1, bottom = -1;
        for (int y=0; y<s->h; ++y) {
            uint32_t *row = (uint32_t *)((uint8_t *)s->pixels+y*s->pitch);
            for (int x=0; x<s->w; ++x) if ((row[x] >> 24) > 10) {
                left = MIN(left,x);
                top = MIN(top,y);
                right = MAX(right,x);
                bottom = MAX(bottom,y);
            }
        }
        if (right >= left) box = (fj_rect){left,top,right-left+1,bottom-top+1};
        *crop = box.y;
    }
    if (crop) {
        s->pixels += box.y*(s->pitch/4)+box.x;
        s->w = box.w;
        s->h = box.h;
        fj_clip(s,NULL);
    }
    return s;
}

static void draw_run(App *a, Layout *run, fj_rect bounds, uint32_t c, bool symbol)
{
    if (!run) return;
    int top;
    fj_surface *tex = run->texture;
    if (!tex) {
        tex = texture(a,run,symbol ? &top : NULL);
        if (!tex) return;
        size_t bytes = (size_t)tex->w*tex->h*4;
        if (a->fonts.texture_bytes+bytes <= CACHE_BYTES) {
            a->fonts.texture_bytes += bytes;
            run->texture = tex;
        }
    }
    int w = MIN(tex->w,bounds.w), h = MIN(tex->h,bounds.h);
    if (symbol) {
        float scale = MIN((float)w/tex->w,(float)h/tex->h);
        w = MAX(1,(int)roundf(tex->w*scale));
        h = MAX(1,(int)roundf(tex->h*scale));
        bounds.x += (bounds.w-w)/2;
    }
    fj_rect dest = {bounds.x,bounds.y+(bounds.h-h)/2,w,h};
    fj_blit(a->canvas,dest,tex,NULL,run->color ? 0xffffff : c,FJ_LINEAR);
    if (!run->texture) fj_surface_free(tex);
}

// Return a bound on the painted width, including any permitted overhang.
int grid_text(App *a, Face *font, const char *s, size_t len, fj_rect cells,
              uint32_t c, uint32_t paper, bool symbol, int clear_width)
{
    Layout *run = layout(&a->fonts,font,s,len);
    if (!run) return 0;
    if (!symbol && run->w <= cells.w) {
        if (a->fonts.proportional) cells.x += (cells.w-run->w)/2;
        cells.y += (cells.h-font->height)/2;
        cells.h = run->h;
        if (!run->color) {
            // A mark, an overhang or an image can put other ink behind the
            // mask. Only skip the destination read on untouched background.
            bool solid = !run->overlap && run->w <= clear_width;
            paint(&a->fonts,run,a->canvas,a->canvas->clip,cells.x-run->left,cells.y-run->top,
                  shades(&a->fonts,c,paper),solid);
            return a->fonts.proportional ? cells.w : run->w;
        }
    }
    draw_run(a,run,cells,c,symbol);
    return cells.w;
}

void make_wordmark(App *a, Face *font)
{
    static const char wordmark[] = "Torden";
    Layout *run = shape(&a->fonts,font,wordmark,sizeof(wordmark)-1);
    int top = 0;
    if (a->wordmark) fj_surface_free(a->wordmark);
    a->wordmark = run ? texture(a,run,&top) : NULL;
    if (a->wordmark)
        a->fonts.title_baseline = (px(a,HEADER_HEIGHT)-a->wordmark->h)/2 + font->ascent-run->top-top;
    free(run);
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

static void label(App *a, Layout *run, int x, int y, uint32_t c)
{
    if (run) draw_run(a,run,(fj_rect){x,y,run->w,run->h},c,false);
}

void ui_text(App *a, const char *s, int x, int center_y, uint32_t c)
{
    label(a,ui_layout(a,s,strlen(s)),x,center_y-a->fonts.ui.height/2,c);
}

void clipped_text(App *a, const char *s, int x, fj_rect bounds, uint32_t c, bool header)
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
    fj_clip(a->canvas,&bounds);
    label(a,run,x,y+(header && run ? run->top : 0),c);
    if (clipped) {
        if (run) x += run->w;
        label(a,ui_layout(a,"…",strlen("…")),x,y,c);
    }
    fj_clip(a->canvas,NULL);
}

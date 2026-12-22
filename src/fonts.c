#include "torden.h"
#include "advances.h"
#include <limits.h>

static FT_Library library;

void font_add(Fonts *f, const char *name, bool mono)
{
    if (!name || !name[0] || strlen(name) >= FONT_NAME) return;
    if (f->count && !strcasecmp(name,f->items[0].name)) return;
    if (f->count == f->capacity) {
        int capacity = f->capacity ? MAX(128,f->capacity*2) : 1;
        Family *items = realloc(f->items, sizeof(*items) * capacity);
        if (!items) return;
        f->capacity = capacity;
        f->items = items;
    }
    Family *family = &f->items[f->count++];
    snprintf(family->name,sizeof(family->name),"%s",name);
    family->mono = mono;
}

static int by_name(const void *x, const void *y)
{
    const Family *a = x, *b = y;
    return strcasecmp(a->name,b->name);
}

static int compare(const void *x, const void *y)
{
    const Family *a = x, *b = y;
    if (a->mono != b->mono) return a->mono ? -1 : 1;
    return by_name(a,b);
}

static void close_face(Face *f)
{
    if (f->hb) hb_font_destroy(f->hb);
    if (f->ft) FT_Done_Face(f->ft);
    free(f->owned);
    *f = (Face){0};
}

static int scaled(FT_Face face, int units)
{
    return (int)((FT_MulFix(units,face->size->metrics.y_scale)+63) >> 6);
}

// Each size gets an independent FreeType face. Copies borrow the source bytes
// or path from the original, which remains alive until all copies are closed.
static Face open_face(FT_Open_Args source, void *owned, int pixels, int index, bool ligatures)
{
    Face f = {.source=source, .owned=owned, .pixels=pixels, .ligatures=ligatures};
    if (FT_Open_Face(library,&source,index,&f.ft)) goto fail;
    FT_Face face = f.ft;
    if (FT_Set_Pixel_Sizes(face,0,pixels)) {
        if (!face->num_fixed_sizes) goto fail;
        int best = 0;
        for (int i=1; i<face->num_fixed_sizes; ++i)
            if (abs(face->available_sizes[i].height-pixels) < abs(face->available_sizes[best].height-pixels))
                best = i;
        if (FT_Select_Size(face,best)) goto fail;
    }
    f.hb = hb_ft_font_create(face,NULL);
    if (!f.hb || f.hb == hb_font_get_empty()) goto fail;
    hb_ft_font_set_load_flags(f.hb,FT_LOAD_DEFAULT);
    f.hb = cache_advances(f.hb);
    if (FT_IS_SCALABLE(face)) {
        f.ascent = scaled(face,face->ascender);
        f.height = scaled(face,face->ascender-face->descender);
    } else {
        f.ascent = (int)((face->size->metrics.ascender+63) >> 6);
        f.height = (int)((face->size->metrics.height+63) >> 6);
    }
    if (f.height <= 0 || f.height > 16384) goto fail;
    return f;
fail:
    close_face(&f);
    return (Face){0};
}

Face font_memory(void *data, size_t length, float size, int index, bool ligatures)
{
    if (!data || length > LONG_MAX) { free(data); return (Face){0}; }
    FT_Open_Args source = {.flags=FT_OPEN_MEMORY, .memory_base=data, .memory_size=(long)length};
    return open_face(source,data,(int)size,index,ligatures);
}

Face font_file(const char *path, float size, int index, bool ligatures)
{
    FT_Open_Args source = {.flags=FT_OPEN_PATHNAME, .pathname=strdup(path)};
    if (!source.pathname) return (Face){0};
    return open_face(source,source.pathname,(int)size,index,ligatures);
}

static Face asset_font(Asset asset, int pixels, bool ligatures)
{
    FT_Open_Args source = {.flags=FT_OPEN_MEMORY, .memory_base=asset.data, .memory_size=(long)asset.length};
    return open_face(source,NULL,pixels,0,ligatures);
}

static Face copy_face(const Face *src, int pixels)
{
    return open_face(src->source,NULL,pixels,(int)src->ft->face_index,src->ligatures);
}

static Face ui_copy(const Face *source, int pixels)
{
    // Symbol charmaps can turn ASCII into icons even with a fallback attached.
    if (!source->ft || !FT_Get_Char_Index(source->ft,'A') || !FT_Get_Char_Index(source->ft,'a'))
        return (Face){0};
    return copy_face(source,pixels);
}

bool fonts_init(App *a)
{
    Fonts *f = &a->fonts;
    if (FT_Init_FreeType(&library)) return app_error("Cannot initialize FreeType.");
    f->buffer = hb_buffer_create();
    font_add(f,"JetBrains Mono",true);
    f->size = 12;
    f->ligatures = true;
    return f->count && hb_buffer_allocation_successful(f->buffer);
}

void fonts_list(Fonts *f)
{
    if (f->listed) return;
    f->listed = true;
    system_fonts(f);
    if (f->count <= 2) return;
    // Font managers often return one record per style. Collapse families
    // before sorting monospace first, leaving the bundled face at index 0.
    qsort(f->items+1,f->count-1,sizeof(Family),by_name);
    int n = 2;
    for (int i=2; i<f->count; ++i) {
        if (by_name(&f->items[i],&f->items[n-1])) f->items[n++] = f->items[i];
        else f->items[n-1].mono |= f->items[i].mono;
    }
    f->count = n;
    qsort(f->items+1,n-1,sizeof(Family),compare);
    Family *items = realloc(f->items,n*sizeof(*items));
    if (items) {
        f->items = items;
        f->capacity = n;
    }
}

static void measure_grid(Fonts *f)
{
    static const char sample[] = "abcdefghijklmnopqrstuvwxyz ABCDEFGHIJKLMNOPQRSTUVWXYZ "
                                 "0123456789 abcdefghijklmnopqrstuvwxyz .,:;/-_()[] ";
    Face *regular = &f->terminal[0];
    FT_Face face = regular->ft;
    int sum = 0, count = 0, first = 0;
    f->proportional = false;
    for (const char *p = sample; *p; ++p) {
        if (FT_Load_Char(face,(unsigned char)*p,FT_LOAD_DEFAULT)) continue;
        int advance = (int)((face->glyph->advance.x+63) >> 6);
        if (advance <= 0 || advance > 16384) continue;
        if (!count) first = advance;
        else if (advance != first) f->proportional = true;
        sum += advance;
        ++count;
    }
    f->cw = count ? (sum + count/2)/count : (int)(regular->pixels*.6f);
    f->cw = MAX(4,f->cw);
    f->ch = regular->height;
    if (FT_IS_SCALABLE(face)) f->ch = MAX(f->ch,scaled(face,face->height));
}

static void close_fonts(Fonts *f)
{
    text_cache_clear(f);
    memset(f->glyphs,0,sizeof(f->glyphs));
    close_face(&f->ui);
    close_face(&f->ui_fallback);
    for (int i=3; i>=0; --i) close_face(&f->terminal[i]);
    close_face(&f->fallback);
    close_face(&f->icons);
    close_face(&f->symbols);
    close_face(&f->emoji);
}

static Face open_style(const Fonts *f, int index, int em, int style, Face *regular)
{
    Face face = index ? system_face(f->items[index].name,(float)em,style,f->ligatures)
                      : asset_font(jetbrains[style],em,f->ligatures);
    if (!face.ft && regular) {
        face = copy_face(regular,em);
        face.synthetic = style;
    }
    return face;
}

static Face *symbol_face(Face *face, Asset asset, int em, uint32_t cp)
{
    if (!face->ft) *face = asset_font(asset,em,true);
    return face->ft && FT_Get_Char_Index(face->ft,cp) ? face : NULL;
}

static Face *find_glyph(Fonts *f, int style, uint32_t cp)
{
    Face *regular = &f->terminal[0], *requested = &f->terminal[style];
    int em = regular->pixels;
    if (!requested->ft) *requested = open_style(f,f->current,em,style,regular);
    if (!requested->ft) requested = regular;
    bool private_use = (cp >= 0xe000 && cp <= 0xf8ff) || cp >= 0xf0000;
    Face *font = private_use ? symbol_face(&f->icons,nerd_icons,em,cp) : NULL;
    if (font) return font;
    if (FT_Get_Char_Index(requested->ft,cp)) return requested;
    if (f->fallback.ft && FT_Get_Char_Index(f->fallback.ft,cp)) return &f->fallback;
    font = symbol_face(&f->symbols,noto_symbols,em,cp);
    if (!font) font = symbol_face(&f->emoji,noto_emoji,em,cp);
    if (!font && !private_use) font = symbol_face(&f->icons,nerd_icons,em,cp);
    return font ? font : requested;
}

Face *font_for_glyph(Fonts *f, int style, uint32_t cp)
{
    Glyph *slot = &f->glyphs[style][cp < 128 ? cp : 128 + cp % 128];
    if (!slot->font || slot->codepoint != cp)
        *slot = (Glyph){cp,find_glyph(f,style,cp)};
    return slot->font;
}

bool font_select(App *a, int index, int size)
{
    Fonts *f = &a->fonts;
    if (index < 0 || index >= f->count || size < MIN_FONT_SIZE || size > MAX_FONT_SIZE) return false;
    int em = (int)roundf(size * a->scale * 96.0f / 72.0f);
    Face regular = open_style(f,index,em,0,NULL);
    if (!regular.ft) return false;
    Face bold = open_style(f,index,em,1,&regular);
    if (!bold.ft) { close_face(&regular); return false; }
#ifdef _WIN32
    const int ui_size = 14;
#else
    const int ui_size = 13;
#endif
    Face ui = ui_copy(&regular,px(a,ui_size));
    if (!ui.ft) ui = asset_font(jetbrains[0],px(a,ui_size),true);
    if (!ui.ft) { close_face(&bold); close_face(&regular); return false; }
    close_fonts(f);
    f->terminal[0] = regular;
    f->terminal[1] = bold;
    f->ui = ui;
    if (index) {
        f->fallback = asset_font(jetbrains[0],em,f->ligatures);
        f->ui_fallback = asset_font(jetbrains[0],px(a,ui_size),true);
    }
    f->current = index;
    f->size = size;
    measure_grid(f);
    Face title = ui_copy(&bold,px(a,ui_size-1));
    make_wordmark(a,title.ft ? &title : &f->ui);
    close_face(&title);
    f->panel_width = 0;
    if (a->settings.open) settings_measure(a);
    if (a->term.vt) terminal_resize(a);
    a->dirty = true;
    return true;
}

void fonts_destroy(Fonts *f)
{
    close_fonts(f);
    if (f->buffer) hb_buffer_destroy(f->buffer);
    if (library) FT_Done_FreeType(library);
    free(f->items);
}

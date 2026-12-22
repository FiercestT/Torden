#pragma once

#include <hb.h>
#include <stdlib.h>

// The FreeType adapter can repeatedly evict glyphs whose indices differ by
// 256 (e.g. 'p' and '/' in JetBrains Mono). Cache the same hinted advances
// using the high bits of a multiplicative hash. HarfBuzz shapes the full run.
typedef struct { hb_codepoint_t glyph; hb_position_t width; } Advance;

static hb_position_t cached_advance(hb_font_t *font, void *data, hb_codepoint_t glyph, void *user)
{
    (void)user;
    Advance *entry = (Advance *)data + ((glyph*2654435761u) >> 24);
    if (!glyph || entry->glyph != glyph) {
        entry->glyph = glyph;
        entry->width = hb_font_get_glyph_h_advance(hb_font_get_parent(font),glyph);
    }
    return entry->width;
}

// Consumes one reference. Torden gives every size/style its own immutable
// face and accesses it only on the rendering thread.
static hb_font_t *cache_advances(hb_font_t *base)
{
    Advance *cache = calloc(256,sizeof(*cache));
    if (!cache) return base;
    hb_font_t *font = hb_font_create_sub_font(base);
    hb_font_funcs_t *ops = hb_font_funcs_create();
    if (font == hb_font_get_empty() || ops == hb_font_funcs_get_empty()) {
        hb_font_funcs_destroy(ops);
        hb_font_destroy(font);
        free(cache);
        return base;
    }
    hb_font_funcs_set_glyph_h_advance_func(ops,cached_advance,NULL,NULL);
    hb_font_set_funcs(font,ops,cache,free);
    hb_font_funcs_destroy(ops);
    hb_font_destroy(base); // The sub-font holds its own reference.
    return font;
}

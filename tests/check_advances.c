// From the project root on Linux:
// cc -std=c17 tests/check_advances.c $(pkg-config --cflags --libs harfbuzz freetype2) -o /tmp/advances
// /tmp/advances assets/fonts/*.ttf
#include "../src/advances.h"
#include <hb-ft.h>
#include <stdio.h>

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr,"%d: %s\n",__LINE__,#expr); exit(1); } } while (0)

static void compare(hb_font_t *font, const char *text, unsigned disable)
{
    static const hb_feature_t off[] = {
        {HB_TAG('c','a','l','t'),0,0,UINT32_MAX}, {HB_TAG('l','i','g','a'),0,0,UINT32_MAX},
        {HB_TAG('c','l','i','g'),0,0,UINT32_MAX}, {HB_TAG('d','l','i','g'),0,0,UINT32_MAX},
        {HB_TAG('h','l','i','g'),0,0,UINT32_MAX}
    };
    hb_buffer_t *buf[2];
    hb_glyph_info_t *info[2];
    hb_glyph_position_t *pos[2];
    unsigned count[2];
    for (int i=0; i<2; ++i) {
        buf[i] = hb_buffer_create();
        hb_buffer_add_utf8(buf[i],text,-1,0,-1);
        hb_buffer_guess_segment_properties(buf[i]);
        hb_shape(i ? font : hb_font_get_parent(font),buf[i],off,disable ? 5 : 0);
        CHECK(hb_buffer_allocation_successful(buf[i]));
        info[i] = hb_buffer_get_glyph_infos(buf[i],&count[i]);
        pos[i] = hb_buffer_get_glyph_positions(buf[i],NULL);
    }
    CHECK(count[0] && count[0] == count[1]);
    for (unsigned j=0; j<count[0]; ++j) {
        CHECK(info[0][j].codepoint == info[1][j].codepoint);
        CHECK(info[0][j].cluster == info[1][j].cluster);
        CHECK(pos[0][j].x_advance == pos[1][j].x_advance);
        CHECK(pos[0][j].y_advance == pos[1][j].y_advance);
        CHECK(pos[0][j].x_offset == pos[1][j].x_offset);
        CHECK(pos[0][j].y_offset == pos[1][j].y_offset);
    }
    hb_buffer_destroy(buf[0]);
    hb_buffer_destroy(buf[1]);
}

static void check_size(FT_Face face, unsigned pixels)
{
    CHECK(!FT_Set_Pixel_Sizes(face,0,pixels));
    hb_font_t *base = hb_ft_font_create(face,NULL);
    hb_ft_font_set_load_flags(base,FT_LOAD_DEFAULT);
    hb_font_t *font = cache_advances(base);
    CHECK(hb_font_get_parent(font) == base);
    for (int pass=0; pass<2; ++pass) {
        for (unsigned i=0; i<768; ++i) {
            hb_codepoint_t id = (i*733u) % face->num_glyphs;
            CHECK(hb_font_get_glyph_h_advance(font,id) == hb_font_get_glyph_h_advance(base,id));
        }
        for (unsigned off=0; off<2; ++off) {
            compare(font,"p/p/2b2b3c3c9d9d /api/v1/2b3c9d 200 OK 356 μs",off);
            compare(font,"!= === --> <= <=> => ... ffi To AV ZW",off);
            compare(font,"e\xcc\x81 Å β ⣿ ❤︎ 🌊 👩🏽‍💻 你好",off);
            compare(font,"العربية ١٢٣",off);
            compare(font,"हिन्दी",off);
        }
    }
    hb_font_destroy(font);
}

int main(int argc, char **argv)
{
    FT_Library lib;
    CHECK(argc > 1 && !FT_Init_FreeType(&lib));
    for (int i=1; i<argc; ++i) {
        FT_Face face;
        CHECK(!FT_New_Face(lib,argv[i],0,&face));
        CHECK(face->num_glyphs > 0);
        check_size(face,11);
        check_size(face,16);
        check_size(face,25);
        check_size(face,48);
        FT_Done_Face(face);
        printf("PASS: %s\n",argv[i]);
    }
    FT_Done_FreeType(lib);
    return 0;
}

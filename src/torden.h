#pragma once

#include "assets.h"
#include <fjord.h>
#include <hb-ft.h>
#include <ghostty/vt.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include <math.h>
#include <ctype.h>

#ifdef _WIN32
#define strcasecmp _stricmp
#define strncasecmp _strnicmp
#define strdup _strdup
#define strtok_r strtok_s
#else
#include <strings.h>
#endif

#ifndef MIN
#define MIN(a,b) ((a) < (b) ? (a) : (b))
#endif
#ifndef MAX
#define MAX(a,b) ((a) > (b) ? (a) : (b))
#endif
static inline int CLAMP(int n, int lo, int hi) { return n < lo ? lo : n > hi ? hi : n; }
static inline uint64_t ticks(void) { return fj_time_ns() / 1000000; }
bool app_error(const char *format, ...);

#define COUNT(a) ((int)(sizeof(a) / sizeof((a)[0])))
#define HEADER_HEIGHT 26
#define HEADER_BUTTON_WIDTH 38
#define HEADER_BUTTONS 4
#define FONT_NAME 192
#define MIN_FONT_SIZE 8
#define MAX_FONT_SIZE 36
#define MAX_IMAGES 64
#define MAX_ROWS 2048
#define MAX_PASTE (8u * 1024 * 1024)

typedef struct {
    const char *name;
    uint32_t bg, fg, cursor, cursor_text, selection, selection_text, ansi[16];
} Theme;

typedef struct {
    char name[FONT_NAME];
    bool mono;
} Family;

typedef struct {
    FT_Face ft;
    hb_font_t *hb;
    FT_Open_Args source;
    void *owned;
    int pixels, ascent, height, synthetic;
    bool ligatures;
} Face;

typedef struct Layout Layout;

typedef struct {
    uint32_t codepoint;
    Face *font;
} Glyph;

typedef struct {
    Face *font;
    uint64_t used;
    uint32_t index;
    int left, top, w, h;
    bool color;
    uint8_t *pixels;
} GlyphImage;

typedef struct {
    Family *items;
    int count, capacity, current, size;
    bool ligatures, listed, proportional;
    hb_buffer_t *buffer;
    Face terminal[4], fallback, symbols, icons, emoji, ui, ui_fallback;
    Glyph glyphs[4][256];
    Layout *layouts[128][8], *long_run;
    GlyphImage bitmaps[32][8];
    uint32_t shades[16][256];
    uint64_t use;
    size_t bitmap_bytes, texture_bytes;
    int cw, ch, title_baseline, label_width, panel_width;
} Fonts;

typedef struct {
    uint32_t id;
    bool used;
    uint64_t generation;
    fj_surface *texture;
} Image;

// Half-open range of columns that may differ from the default background.
typedef struct { uint16_t left, right; } RowSpan;

typedef struct {
    struct ScrollCache *scroll;
    GhosttyRenderStateRowId middle;
    bool valid, was_dense;
    int cursor_x, cursor_y, painted;
    GhosttyCursorStyle cursor_style;
    uint32_t cursor_color, fg, bg;
    struct { uint16_t start, end, painted; RowSpan coverage; } rows[MAX_ROWS];
} GridCache;

typedef struct {
    fj_rect rects[16];
    int count;
} Damage;

typedef struct {
    uint8_t bytes[128];
    size_t len;
    uint64_t next;
    bool pending;
} Hover;

typedef struct {
    GhosttyTerminal vt;
    GhosttyRenderState state;
    GhosttyRenderStateRowIterator row;
    GhosttyRenderStateRowCells cells;
    GhosttyRenderStateImageIterator images;
    GhosttyKeyEncoder keyboard;
    GhosttyKeyEvent key;
    GhosttyMouseEncoder mouse;
    GhosttyMouseEvent pointer;
    Hover hover;
    GridCache grid;
    Image cache[MAX_IMAGES];
    uint64_t sync_start, last_present, input_until, compressed_activity;
#ifdef __linux__
    uint64_t bulk_until;
#endif
    uint64_t clear_until_ns;
    int cols, rows, x, y;
    int anchor_x, anchor_y;
    char title[1024 + 1]; // libghostty-vt caps OSC 0/2 titles at 1024 bytes.
    bool selecting, moved, focused, title_pending, had_images;
    fj_mod mods;
    uint8_t sent_button;
} Terminal;

typedef struct {
    char *name;
    char *path;
    const char *args;
} Shell;

typedef struct {
    Shell *items;
    int count, active, selected, automatic;
} Shells;

// The saved preference is distinct from the shell chosen for this launch.
#define SHELL_AUTO (-1)
static inline int shell_index(const Shells *s)
{
    return s->selected == SHELL_AUTO ? s->automatic : s->selected;
}

typedef enum {
    FIELD_SHELL, FIELD_THEME, FIELD_FAMILY, FIELD_SIZE, FIELD_CARET, FIELD_LIGATURES,
    FIELD_TITLE, FIELD_COUNT
} Field;
typedef enum {
    TITLE_BOTH, TITLE_ONLY, TITLE_TORDEN, TITLE_NONE
} TitleMode;

typedef struct {
    const char *name;
    GhosttyCursorStyle style;
} Caret;

typedef struct {
    bool open, expanded;
    Field field, hover;
    int first, highlight, matches;
    char search[FONT_NAME];
} Settings;

typedef struct {
    fj_key key;
    GhosttyMods mods;
} Keybind;

typedef struct {
    fj_scan tap;
    fj_key text;
    int held;
    uint8_t action[FJ_SCAN_COUNT];
} ShortcutState;

typedef struct {
    fj_app *events;
    fj_window *window;
    fj_surface *canvas; // Borrowed from fj_frame until fj_present.
    fj_surface *logo;
    fj_surface *wordmark;
    int width, height, mx, my;
    int normal_w, normal_h; // Window coordinates, not framebuffer pixels.
    float scale;
    bool running, dirty, maximized, hide_titlebar, paste_requested;
    char *pending_paste;
    const char *notice;
    int header_hover;
    TitleMode title_mode;
    const Theme *theme;
    int *option_indices; // Filtered row -> original theme or font index.
    const Caret *caret; // NULL lets the application choose the shape.
    Keybind zoom_in, zoom_out, toggle_titlebar;
    ShortcutState shortcuts;
    Shells shells;
    Fonts fonts;
    Terminal term;
    Settings settings;
    char config[1024];
} App;

extern const Theme themes[];
extern const int theme_count;
bool theme_is_light(const Theme *theme);

static inline int px(const App *a, int n) { return (int)lroundf(a->scale * n); }
static inline int content_y(const App *a, int offset)
{
    return px(a,(a->hide_titlebar ? 0 : HEADER_HEIGHT) + offset);
}
static inline uint32_t blend(uint32_t a, uint32_t b, unsigned percent)
{
    unsigned x = 100 - percent;
    unsigned r = ((a >> 16) * x + (b >> 16) * percent) / 100;
    unsigned g = (((a >> 8) & 255) * x + ((b >> 8) & 255) * percent) / 100;
    return (r << 16) | (g << 8) | (((a & 255) * x + (b & 255) * percent) / 100);
}
static inline GhosttyColorRgb rgb(uint32_t v)
{
    return (GhosttyColorRgb){(uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v};
}
static inline uint32_t color(GhosttyColorRgb v) { return (v.r << 16) | (v.g << 8) | v.b; }

void fill(App *a, fj_rect rect, uint32_t c);
void clear_frame(App *a, uint32_t c);
void damage_add(Damage *damage, fj_rect rect);
void line(App *a, int x, int y, int x2, int y2, uint32_t c);
void ui_text(App *a, const char *s, int x, int center_y, uint32_t c);
void clipped_text(App *a, const char *s, int x, fj_rect bounds, uint32_t ink, bool header);
int grid_text(App *a, Face *font, const char *s, size_t len, fj_rect cells,
              uint32_t ink, uint32_t paper, bool symbol, int clear_width);
void text_cache_clear(Fonts *f);
void make_wordmark(App *a, Face *font);
int text_width(App *a, const char *s);
void draw_frame(App *a);
void draw_notice(App *a);
void dismiss_notice(App *a);
void handle_notice(App *a, const fj_event *event);
void draw_cell_graphic(App *a, uint32_t cp, fj_rect cell, uint32_t fg, uint32_t bg);
void draw_caret(App *a, GhosttyCursorStyle style, fj_rect rect, uint32_t color);
void draw_settings(App *a);
void settings_measure(App *a);
int header_action(const App *a);
void header_click(App *a, int button);
void toggle_settings(App *a);
bool settings_event(App *a, const fj_event *e);
void settings_load(App *a);
void settings_save_window(const App *a);

bool fonts_init(App *a);
void fonts_list(Fonts *fonts);
void fonts_destroy(Fonts *fonts);
bool font_select(App *a, int index, int size);
Face *font_for_glyph(Fonts *f, int style, uint32_t codepoint);
void font_add(Fonts *fonts, const char *name, bool mono);
void system_fonts(Fonts *fonts);
Face system_face(const char *name, float size, int style, bool ligatures);
Face font_file(const char *path, float size, int index, bool ligatures);
Face font_memory(void *data, size_t length, float size, int index, bool ligatures);

bool terminal_init(App *a);
void terminal_update_title(App *a);
void terminal_free(App *a);
void terminal_resize(App *a);
void terminal_theme(App *a);
bool terminal_update(App *a);
bool terminal_draw(App *a, Damage *damage);
bool terminal_idle(App *a);
void terminal_scroll(App *a, int rows);
bool terminal_mode(App *a, GhosttyMode mode);
void terminal_focus(App *a, bool focus);
GhosttyMods modifiers(fj_mod mod);
void terminal_input(App *a, const fj_event *event);
int terminal_hover_wait(Terminal *t, int timeout);
void terminal_cancel_drag(App *a);
void images_init(void);
fj_surface *read_icon(void);
typedef struct Placements Placements;
Placements *image_placements(App *a);
void draw_images(App *a, Placements *list, GhosttyImageLayer layer);
void images_finish(Terminal *t, Placements *list);

typedef struct { int cols, rows, width, height; } GridSize;
static inline GridSize grid_size(const App *a)
{
    int cols = a->term.cols, rows = a->term.rows;
    return (GridSize){cols,rows,cols*a->fonts.cw,rows*a->fonts.ch};
}

void shell_add(Shells *shells, const char *name, const char *path, const char *args);
void shells_destroy(Shells *shells);
void system_shells(Shells *shells);
#ifndef _WIN32
void path_shells(Shells *shells, const char *wanted);
void scan_shells(App *a);
void collect_shells(Shells *shells);
int host_try_write(const uint8_t *data, int count);
#endif
bool pty_open(fj_app *events, GridSize size, const Shell *shell, const char *directory);
bool pty_send(const void *data, size_t len);
void pty_reply(const void *data, size_t len);
void pty_resize(GridSize size);
bool pty_drain(App *a, bool pending_bulk);
void pty_close(void);
bool host_open(GridSize size, const Shell *shell, const char *directory);
int host_read(uint8_t *data, int capacity);
bool host_write(const uint8_t *data, int count);
void host_resize(GridSize size);
void host_stop(void);
void host_close(void);

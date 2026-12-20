#include "torden.h"

static void respond(GhosttyTerminal vt, void *ctx, const uint8_t *data, size_t len)
{
    (void)vt; (void)ctx;
    pty_reply(data,len);
}

static void title_changed(GhosttyTerminal vt, void *ctx)
{
    (void)vt;
    // Coalesce OSC 0/2 bursts. Only publish the final title of each frame.
    App *a = ctx;
    if (a->title_mode == TITLE_BOTH || a->title_mode == TITLE_ONLY)
        a->term.title_pending = true;
}

void terminal_update_title(App *a)
{
    Terminal *t = &a->term;
    t->title_pending = false;
    GhosttyString raw = {0};
    if (a->title_mode == TITLE_BOTH || a->title_mode == TITLE_ONLY)
        ghostty_terminal_get(t->vt,GHOSTTY_TERMINAL_DATA_TITLE,&raw);

    // Keep titles on one line and drop directional overrides. Ghostty's
    // byte limit can leave the last UTF-8 character incomplete.
    const char *src = (const char *)raw.ptr;
    size_t remaining = SDL_min(raw.len,sizeof(t->title)-1);
    char *out = t->title;
    while (remaining) {
        const char *start = src;
        Uint32 cp = SDL_StepUTF8(&src,&remaining);
        if (!cp) break;
        if (cp == SDL_INVALID_UNICODE_CODEPOINT && src-start == 1) continue;
        if (cp < 32 || (cp >= 0x7f && cp <= 0x9f) || cp == 0x061c || cp == 0xfeff ||
            cp == 0x200e || cp == 0x200f || (cp >= 0x2028 && cp <= 0x202e) ||
            (cp >= 0x2066 && cp <= 0x206f)) continue;
        if (cp == ' ' && (out == t->title || out[-1] == ' ')) continue;
        memcpy(out,start,src-start);
        out += src-start;
    }
    if (out > t->title && out[-1] == ' ') --out;
    *out = 0;
    if (a->title_mode == TITLE_BOTH && !strcmp(t->title,"Torden")) t->title[0] = 0;

    // Keep a name in task switchers even when the header has no text.
    char name[sizeof(t->title) + sizeof("Torden ")];
    SDL_snprintf(name,sizeof(name),"%s%s",a->title_mode == TITLE_BOTH ? "Torden " : "",t->title);
    SDL_SetWindowTitle(a->window,*t->title ? name : "Torden");
}

static bool report_size(GhosttyTerminal vt, void *ctx, GhosttySizeReportSize *out)
{
    (void)vt;
    App *a = ctx;
    *out = (GhosttySizeReportSize){(uint16_t)a->term.rows,(uint16_t)a->term.cols,
                                  (uint32_t)a->fonts.cw,(uint32_t)a->fonts.ch};
    return true;
}

static GhosttyString version(GhosttyTerminal vt, void *ctx)
{
    (void)vt; (void)ctx;
    static const uint8_t name[] = "Torden " TORDEN_VERSION;
    return (GhosttyString){name,sizeof(name)-1};
}

static bool scheme(GhosttyTerminal vt, void *ctx, GhosttyColorScheme *out)
{
    (void)vt;
    *out = theme_is_light(((App *)ctx)->theme)
        ? GHOSTTY_COLOR_SCHEME_LIGHT : GHOSTTY_COLOR_SCHEME_DARK;
    return true;
}

bool terminal_mode(App *a, GhosttyMode mode)
{
    GhosttyTerminalModeConfig query = {mode,false};
    return !ghostty_terminal_get(a->term.vt,GHOSTTY_TERMINAL_DATA_MODE,&query) && query.value;
}

void terminal_theme(App *a)
{
    a->term.grid.valid = false;
    GhosttyTerminal vt = a->term.vt;
    GhosttyColorRgb fg = rgb(a->theme->fg), bg = rgb(a->theme->bg), cursor = rgb(a->theme->cursor);
    GhosttyColorRgb palette[256];
    ghostty_color_palette_default(palette);
    for (int i=0; i<16; ++i) palette[i] = rgb(a->theme->ansi[i]);
    ghostty_terminal_set(vt,GHOSTTY_TERMINAL_OPT_COLOR_FOREGROUND,&fg);
    ghostty_terminal_set(vt,GHOSTTY_TERMINAL_OPT_COLOR_BACKGROUND,&bg);
    ghostty_terminal_set(vt,GHOSTTY_TERMINAL_OPT_COLOR_CURSOR,&cursor);
    ghostty_terminal_set(vt,GHOSTTY_TERMINAL_OPT_COLOR_PALETTE,palette);
    if (terminal_mode(a,ghostty_mode_new(2031,false))) {
        GhosttyColorScheme current;
        scheme(vt,a,&current);
        uint8_t data[64];
        size_t len;
        if (!ghostty_color_scheme_report_encode(current,data,sizeof(data),&len)) pty_send(data,len);
    }
    a->dirty = true;
}

static void release_grid(GridCache *grid)
{
    if (grid->texture) SDL_DestroyTexture(grid->texture);
    grid->texture = NULL;
    SDL_free(grid->scroll);
    grid->scroll = NULL;
}

#ifdef _WIN32
// Erasing the display can cut a wrapped line at the scrollback boundary.
// Its old first half must not be joined to a new prompt when widening.
static bool separated_rows(GhosttyTerminal vt)
{
    size_t history = 0;
    if (ghostty_terminal_get(vt,GHOSTTY_TERMINAL_DATA_SCROLLBACK_ROWS,&history) || !history) return false;
    GhosttyGridRef ref;
    GhosttyRow row;
    bool wrap, continuation;
    GhosttyPoint last = {.tag=GHOSTTY_POINT_TAG_HISTORY,.value.coordinate.y=(uint32_t)history-1};
    GhosttyPoint top = {.tag=GHOSTTY_POINT_TAG_ACTIVE};
    return !ghostty_terminal_grid_ref(vt,last,&ref) && !ghostty_grid_ref_row(&ref,&row) &&
           !ghostty_row_get(row,GHOSTTY_ROW_DATA_WRAP,&wrap) && wrap &&
           !ghostty_terminal_grid_ref(vt,top,&ref) && !ghostty_grid_ref_row(&ref,&row) &&
           !ghostty_row_get(row,GHOSTTY_ROW_DATA_WRAP_CONTINUATION,&continuation) && !continuation;
}
#endif

void terminal_resize(App *a)
{
    Terminal *t = &a->term;
    t->hover = (Hover){0};
    t->grid.valid = false;
    release_grid(&t->grid);
    t->x = px(a,12);
    t->y = content_y(a,9);
    int cols = SDL_clamp((a->width-2*t->x)/a->fonts.cw,2,4096);
#ifdef _WIN32
    bool keep_rows = cols > t->cols && separated_rows(t->vt) && terminal_mode(a,GHOSTTY_MODE_WRAPAROUND);
    GhosttyTerminalModeConfig mode = {GHOSTTY_MODE_WRAPAROUND,false};
    if (keep_rows) ghostty_terminal_set(t->vt,GHOSTTY_TERMINAL_OPT_MODE,&mode);
#endif
    t->cols = cols;
    t->rows = SDL_clamp((a->height-t->y-px(a,7))/a->fonts.ch,1,MAX_ROWS);
    ghostty_terminal_resize(t->vt,(uint16_t)t->cols,(uint16_t)t->rows,a->fonts.cw,a->fonts.ch);
#ifdef _WIN32
    if (keep_rows) {
        mode.value = true;
        ghostty_terminal_set(t->vt,GHOSTTY_TERMINAL_OPT_MODE,&mode);
    }
#endif
    GridSize grid = grid_size(a);
    GhosttyMouseEncoderSize size = GHOSTTY_INIT_SIZED(GhosttyMouseEncoderSize);
    size.cell_width = a->fonts.cw;
    size.cell_height = a->fonts.ch;
    size.screen_width = grid.width;
    size.screen_height = grid.height;
    ghostty_mouse_encoder_set(t->mouse,GHOSTTY_MOUSE_ENCODER_OPT_SIZE,&size);
    pty_resize(grid);
    a->dirty = true;
}

bool terminal_init(App *a)
{
    Terminal *t = &a->term;
    images_init();
    if (ghostty_terminal_new(NULL,&t->vt,80,24) ||
        ghostty_render_state_new(NULL,&t->state) ||
        ghostty_render_state_row_iterator_new(NULL,&t->row) ||
        ghostty_render_state_row_cells_new(NULL,&t->cells) ||
        ghostty_render_state_image_iterator_new(NULL,&t->images) ||
        ghostty_key_encoder_new(NULL,&t->keyboard) || ghostty_key_event_new(NULL,&t->key) ||
        ghostty_mouse_encoder_new(NULL,&t->mouse) || ghostty_mouse_event_new(NULL,&t->pointer))
        return SDL_SetError("Could not initialize libghostty-vt.");
    size_t lines = 10000, bytes = 64 * 1024 * 1024;
    uint64_t image_limit = 64 * 1024 * 1024;
    // Limit a single unfinished graphics command, not a whole chunked image.
    size_t chunk_limit = 8 * 1024 * 1024;
    ghostty_terminal_set(t->vt,GHOSTTY_TERMINAL_OPT_USERDATA,a);
    ghostty_terminal_set(t->vt,GHOSTTY_TERMINAL_OPT_TITLE_CHANGED,(const void *)title_changed);
    ghostty_terminal_set(t->vt,GHOSTTY_TERMINAL_OPT_WRITE_PTY,(const void *)respond);
    ghostty_terminal_set(t->vt,GHOSTTY_TERMINAL_OPT_SIZE,(const void *)report_size);
    ghostty_terminal_set(t->vt,GHOSTTY_TERMINAL_OPT_XTVERSION,(const void *)version);
    ghostty_terminal_set(t->vt,GHOSTTY_TERMINAL_OPT_COLOR_SCHEME,(const void *)scheme);
    ghostty_terminal_set(t->vt,GHOSTTY_TERMINAL_OPT_SCROLLBACK_MAX_BYTES,&bytes);
    ghostty_terminal_set(t->vt,GHOSTTY_TERMINAL_OPT_SCROLLBACK_MAX_LINES,&lines);
#ifdef _WIN32
    // ConPTY's screen has no scrollback. Pulling history into a wider grid
    // would move the prompt and resurrect lines after a screen clear.
    bool pull_history = false;
    ghostty_terminal_set(t->vt,GHOSTTY_TERMINAL_OPT_RESIZE_PULL_SCROLLBACK,&pull_history);
#endif
    ghostty_terminal_set(t->vt,GHOSTTY_TERMINAL_OPT_KITTY_IMAGE_STORAGE_LIMIT,&image_limit);
    ghostty_terminal_set(t->vt,GHOSTTY_TERMINAL_OPT_APC_MAX_BYTES_KITTY,&chunk_limit);
    terminal_theme(a);
    terminal_resize(a);
    return true;
}

void terminal_free(App *a)
{
    Terminal *t = &a->term;
    release_grid(&t->grid);
    images_finish(t,NULL);
    ghostty_mouse_event_free(t->pointer);
    ghostty_mouse_encoder_free(t->mouse);
    ghostty_key_event_free(t->key);
    ghostty_key_encoder_free(t->keyboard);
    ghostty_render_state_image_iterator_free(t->images);
    ghostty_render_state_row_cells_free(t->cells);
    ghostty_render_state_row_iterator_free(t->row);
    ghostty_render_state_free(t->state);
    ghostty_terminal_free(t->vt);
}

typedef struct {
    int start, end;
    uint32_t fg, bg;
    Face *font;
    bool symbol;
    GhosttyStyleFlags flags;
    char bytes[4096];
    size_t len;
} Run;

static void flush(App *a, Run *run, int y, int next, int caret_x)
{
    if (!run->len) return;
    int x = a->term.x + run->start * a->fonts.cw;
    int width = (run->end - run->start) * a->fonts.cw;
    // A fixed-pitch italic can overhang into unused padding. A proportional
    // glyph must always get exactly its own cells, even at the end of a line.
    if (caret_x >= run->end) next = SDL_min(next,caret_x);
    int spare = !a->fonts.proportional && !run->symbol && run->bg == a->theme->bg
        ? SDL_max(0,next-run->end-1) : 0;
    SDL_Rect bounds = {x,y,width+spare*a->fonts.cw,a->fonts.ch};
    grid_text(a,run->font,run->bytes,run->len,bounds,run->fg,run->bg,run->symbol);
    if (run->flags & GHOSTTY_STYLE_UNDERLINE_MASK)
        line(a,x,y+a->fonts.ch-2,x+width-1,y+a->fonts.ch-2,run->fg);
    if (run->flags & GHOSTTY_STYLE_FLAG_STRIKETHROUGH)
        line(a,x,y+a->fonts.ch/2,x+width-1,y+a->fonts.ch/2,run->fg);
    run->len = 0;
}

// Renderers without a persistent window surface need their own backbuffer.
static bool target_grid(App *a)
{
    GridCache *grid = &a->term.grid;
    if (!grid->texture) {
        grid->texture = SDL_CreateTexture(a->renderer,SDL_PIXELFORMAT_RGBA32,
                                          SDL_TEXTUREACCESS_TARGET,a->width,a->height);
        if (!grid->texture) return false;
        SDL_SetTextureBlendMode(grid->texture,SDL_BLENDMODE_NONE);
        SDL_SetTextureScaleMode(grid->texture,SDL_SCALEMODE_NEAREST);
    }
    return SDL_SetRenderTarget(a->renderer,grid->texture);
}

static bool dense_grid(const Terminal *t)
{
    return t->grid.painted > t->cols*t->rows/8;
}

// Only keep row snapshots during consecutive short scrolls.
typedef struct ScrollCache {
    GhosttyColorRgb palette[256];
    uint16_t counts[MAX_ROWS]; // painted cells + 1; zero means uncached
    struct { GhosttyCell raw; GhosttyStyle style; } cells[];
} ScrollCache;

static int scroll_distance(Terminal *t)
{
    GhosttyRenderStateRowId prev = t->grid.middle;
    if (!prev.bits[0] && !prev.bits[1]) return 0;
    ghostty_render_state_get(t->state,GHOSTTY_RENDER_STATE_DATA_ROW_ITERATOR,&t->row);
    for (int i=0; ghostty_render_state_row_iterator_next(t->row); ++i) {
        GhosttyRenderStateRowId id;
        if (!ghostty_render_state_row_get(t->row,GHOSTTY_RENDER_STATE_ROW_DATA_ID,&id) &&
            prev.bits[0] == id.bits[0] && prev.bits[1] == id.bits[1]) return t->rows/2-i;
    }
    return 0;
}

static bool scroll_grid(App *a, SDL_Surface *surface, const GhosttyRenderStateColors *colors)
{
    Terminal *t = &a->term;
    if (!surface) return false;
    // Bound both the row snapshots and the amount of pixel data we move.
    ScrollCache *s = t->grid.scroll;
    size_t bytes = sizeof(*s) + t->rows*t->cols*sizeof(*s->cells);
    size_t stride = (size_t)a->fonts.ch * surface->pitch;
    if (bytes > 8*1024*1024 || t->rows*stride > 8*1024*1024) return false;
    int delta = scroll_distance(t);
    if (!delta) return false;
    if (!s) {
        s = SDL_calloc(1,bytes);
        if (!s) return false;
        t->grid.scroll = s;
    } else if (memcmp(s->palette,colors->palette,sizeof(s->palette))) {
        memset(s->counts,0,sizeof(s->counts));
    } else {
        // The surface already contains the last frame. Slide its scanlines
        // (including the uniform side margins) and matching snapshots together.
        int src = SDL_max(delta,0), dst = SDL_max(-delta,0);
        int rows = t->rows - SDL_abs(delta);
        Uint8 *pixels = (Uint8 *)surface->pixels + (size_t)t->y * surface->pitch;
        memmove(pixels + dst*stride,pixels + src*stride,rows*stride);
        memmove(s->cells + dst*t->cols,s->cells + src*t->cols,rows*t->cols*sizeof(*s->cells));
        memmove(s->counts + dst,s->counts + src,rows*sizeof(*s->counts));
        memset(s->counts + (delta > 0 ? rows : 0),0,SDL_abs(delta)*sizeof(*s->counts));
        return true;
    }
    memcpy(s->palette,colors->palette,sizeof(s->palette));
    return true;
}

// Row ids predict motion, not equality. Compare both the opaque cell values
// and their styles. Grapheme clusters can refer to additional external data.
static bool same_row(Terminal *t, int slot)
{
    ScrollCache *s = t->grid.scroll;
    GhosttyRow raw;
    GhosttyCellsView cells;
    bool clusters, styled;
    if (ghostty_render_state_row_get(t->row,GHOSTTY_RENDER_STATE_ROW_DATA_RAW,&raw) ||
        ghostty_row_get(raw,GHOSTTY_ROW_DATA_GRAPHEME,&clusters) || clusters ||
        ghostty_row_get(raw,GHOSTTY_ROW_DATA_STYLED,&styled) ||
        ghostty_render_state_row_get(t->row,GHOSTTY_RENDER_STATE_ROW_DATA_CELLS_RAW,&cells) ||
        cells.len != (size_t)t->cols ||
        (styled && ghostty_render_state_row_get(t->row,GHOSTTY_RENDER_STATE_ROW_DATA_CELLS,&t->cells))) goto skip;
    bool same = s->counts[slot] != 0;
    GhosttyStyle style = {0};
    for (int x=0; x<t->cols; ++x) {
        int i = slot*t->cols + x;
        if (styled && (!ghostty_render_state_row_cells_next(t->cells) ||
            ghostty_render_state_row_cells_get(t->cells,GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_STYLE,&style)))
            goto skip;
        if (cells.ptr[x] != s->cells[i].raw || memcmp(&s->cells[i].style,&style,sizeof(style))) {
            same = false;
            s->cells[i].raw = cells.ptr[x];
            s->cells[i].style = style;
        }
    }
    if (!same) s->counts[slot] = 1;
    return same;
skip:
    s->counts[slot] = 0;
    return false;
}

// Only run on the event thread, after a quiet interval. Ghostty keeps
// visible pages resident and restores compressed history on demand.
bool terminal_idle(App *a)
{
    Terminal *t = &a->term;
    if (t->grid.scroll) release_grid(&t->grid);
    // A full-screen stream can populate text caches even without a grid
    // texture. Drop them once when the screen settles back to a prompt.
    if (t->grid.was_dense && !dense_grid(t)) {
        if (t->grid.texture) {
            release_grid(&t->grid);
            t->grid.valid = false;
        }
        text_cache_clear(&a->fonts);
        t->grid.was_dense = false;
    }
    uint64_t activity;
    if (ghostty_terminal_compression_activity(t->vt,&activity) ||
        activity == t->compressed_activity) return false;
    GhosttyTerminalCompressionResult result;
    if (!ghostty_terminal_compress(t->vt,GHOSTTY_TERMINAL_COMPRESSION_MODE_INCREMENTAL,&result) &&
        result == GHOSTTY_TERMINAL_COMPRESSION_RESULT_PENDING) return true;
    t->compressed_activity = activity;
    return false;
}

// Kitty images may be sandwiched between backgrounds and glyphs. Without
// them the two layers can be painted in a single pass over each changed row.
typedef enum { BACKGROUNDS, GLYPHS, BOTH } Pass;

static void draw_rows(App *a, const GhosttyRenderStateColors *colors,
                      const GhosttyRenderStateCursor *cursor, Pass pass, bool texture, Damage *damage)
{
    Terminal *t = &a->term;
    GridCache *grid = &t->grid;
    ScrollCache *scroll = grid->scroll;
    int cw = a->fonts.cw, ch = a->fonts.ch;
    uint32_t base = color(colors->background);
    bool visible = cursor->visible && cursor->viewport_has_value;
    int cy = visible ? cursor->viewport_y : -1, cx = visible ? cursor->viewport_x : -1;
    uint32_t caret = colors->cursor_has_value ? color(colors->cursor) : a->theme->cursor;
    bool moved = cy != grid->cursor_y || cx != grid->cursor_x ||
                 cursor->visual_style != grid->cursor_style || caret != grid->cursor_color;
    ghostty_render_state_get(t->state,GHOSTTY_RENDER_STATE_DATA_ROW_ITERATOR,&t->row);
    int row = -1, painted = 0;
    Run run = {0};
    while (ghostty_render_state_row_iterator_next(t->row)) {
        if (++row >= t->rows) break;
        if (row == t->rows/2)
            ghostty_render_state_row_get(t->row,GHOSTTY_RENDER_STATE_ROW_DATA_ID,&grid->middle);
        int y = t->y + row*ch;
        int caret_x = row == cy ? cx : -1;
        GhosttyRenderStateRowSelection sel = GHOSTTY_INIT_SIZED(GhosttyRenderStateRowSelection);
        if (ghostty_render_state_row_get(t->row,GHOSTTY_RENDER_STATE_ROW_DATA_SELECTION,&sel))
            sel.start_x = UINT16_MAX;
        if (texture || damage) {
            // Cursor movement and a changing selection can affect otherwise
            // clean rows, including the old location of a filled cursor.
            bool dirty = true;
            if (grid->valid) ghostty_render_state_row_get(t->row,GHOSTTY_RENDER_STATE_ROW_DATA_DIRTY,&dirty);
            if (!dirty && !(moved && (row == cy || row == grid->cursor_y)) &&
                grid->rows[row].start == sel.start_x && grid->rows[row].end == sel.end_x) {
                painted += grid->rows[row].painted;
                continue;
            }
            grid->rows[row].start = sel.start_x;
            grid->rows[row].end = sel.end_x;
            if (scroll) {
                if (row == cy || sel.start_x != UINT16_MAX) scroll->counts[row] = 0;
                else if (same_row(t,row)) {
                    grid->rows[row].painted = scroll->counts[row]-1;
                    painted += grid->rows[row].painted;
                    continue;
                }
            }
            SDL_Rect strip = {t->x,y,cw*t->cols,ch};
            // Keep overhanging glyphs out of neighboring cached rows.
            if (damage) SDL_SetRenderClipRect(a->renderer,&strip);
            if (texture || scroll || grid->valid) fill(a,strip,base);
            if (damage && grid->valid) damage_add(damage,strip);
        }
        // A plain log row needs no per-cell style lookups. Erased cells
        // can still carry their own background, independently of styling.
        GhosttyRow raw;
        bool styled = true;
        if (!ghostty_render_state_row_get(t->row,GHOSTTY_RENDER_STATE_ROW_DATA_RAW,&raw))
            ghostty_row_get(raw,GHOSTTY_ROW_DATA_STYLED,&styled);
        if (ghostty_render_state_row_get(t->row,GHOSTTY_RENDER_STATE_ROW_DATA_CELLS,&t->cells)) continue;
        int col = 0, used = 0;
        GhosttyStyle style = {0};
        while (ghostty_render_state_row_cells_next(t->cells)) {
            int x = col++;
            GhosttyColorRgb fg = colors->foreground, bg = colors->background;
#define CELL(attr, ptr) ghostty_render_state_row_cells_get(t->cells,GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_##attr,ptr)
            if (styled && CELL(STYLE,&style)) style = (GhosttyStyle){0};
            if (style.fg_color.tag != GHOSTTY_STYLE_COLOR_NONE && CELL(FG_COLOR,&fg)) fg = colors->foreground;
            if (CELL(BG_COLOR,&bg)) bg = colors->background;
            uint32_t ink = color(fg), paper = color(bg);
            if (style.flags & GHOSTTY_STYLE_FLAG_INVERSE) {
                uint32_t tmp = ink; ink = paper; paper = tmp;
            }
            if (style.flags & GHOSTTY_STYLE_FLAG_FAINT) ink = blend(paper,ink,55);
            if (x >= sel.start_x && x <= sel.end_x) {
                ink = a->theme->selection_text;
                paper = a->theme->selection;
            }
            if (row == cy && x == cx && cursor->visual_style == GHOSTTY_CURSOR_STYLE_BLOCK) {
                paper = caret;
                ink = paper == a->theme->cursor ? a->theme->cursor_text : base;
            }
            if (pass != GLYPHS && paper != base) fill(a,(SDL_Rect){t->x+x*cw,y,cw,ch},paper);
            if (pass == BACKGROUNDS) continue;
            uint8_t bytes[256];
            GhosttyBuffer buf = {.ptr=bytes,.cap=sizeof(bytes)};
            if (style.flags & GHOSTTY_STYLE_FLAG_INVISIBLE) continue;
            GhosttyResult result = CELL(GRAPHEMES_UTF8,&buf);
            if (result == GHOSTTY_OUT_OF_SPACE) {
                // A long combining sequence must not make the base letter vanish.
                GhosttyCell cell;
                Uint32 base_cp;
                if (CELL(RAW,&cell) || ghostty_cell_get(cell,GHOSTTY_CELL_DATA_CODEPOINT,&base_cp) ||
                    !base_cp || base_cp > 0x10ffff) continue;
                buf.len = SDL_UCS4ToUTF8(base_cp,(char *)bytes) - (char *)bytes;
            } else if (result || !buf.len) continue;
            if (buf.len == 1 && bytes[0] == ' ' && !(style.flags &
                (GHOSTTY_STYLE_UNDERLINE_MASK | GHOSTTY_STYLE_FLAG_STRIKETHROUGH))) continue;
            ++used;
            int span = 1;
            Uint32 cp = bytes[0];
            if (bytes[0] >= 128) {
                const char *str = (const char *)bytes;
                size_t remaining = buf.len;
                cp = SDL_StepUTF8(&str,&remaining);
                GhosttyCell cell;
                GhosttyCellWide wide;
                if (!CELL(RAW,&cell) && !ghostty_cell_get(cell,GHOSTTY_CELL_DATA_WIDE,&wide)) {
                    if (wide == GHOSTTY_CELL_WIDE_SPACER_TAIL || wide == GHOSTTY_CELL_WIDE_SPACER_HEAD) continue;
                    if (wide == GHOSTTY_CELL_WIDE_WIDE) span = 2;
                }
            }
#undef CELL
            if ((cp >= 0x2500 && cp <= 0x259f) || (cp >= 0x2800 && cp <= 0x28ff)) {
                flush(a,&run,y,x,caret_x);
                draw_cell_graphic(a,cp,(SDL_Rect){t->x+x*cw,y,cw,ch},ink,paper);
                continue;
            }
            Face *font = font_for_glyph(&a->fonts,style.flags & 3,cp);
            bool symbol = span == 2 || (cp >= 0x2190 && cp < 0x2c00) ||
                          (cp >= 0xe000 && cp <= 0xf8ff) || cp >= 0x1f000;
            // Batch fixed-pitch text for shaping and ligatures. Variable advances
            // would shift every subsequent cell, so keep each grapheme together
            // but position it independently at Ghostty's column.
            if (run.len && (a->fonts.proportional || x > run.end+1 || run.fg != ink || run.bg != paper ||
                run.flags != style.flags || run.font != font || run.symbol || symbol ||
                run.len+buf.len+1 > sizeof(run.bytes)))
                flush(a,&run,y,x,caret_x);
            if (!run.len) {
                run.start = x;
                run.fg = ink;
                run.bg = paper;
                run.flags = style.flags;
                run.font = font;
                run.symbol = symbol;
            } else if (run.end < x) run.bytes[run.len++] = ' ';
            memcpy(run.bytes+run.len,bytes,buf.len);
            run.len += buf.len;
            run.end = x + span;
        }
        flush(a,&run,y,t->cols,caret_x);
        if (scroll && scroll->counts[row]) scroll->counts[row] = (uint16_t)(used+1);
        grid->rows[row].painted = (uint16_t)used;
        painted += used;
    }
    grid->painted = painted;
    grid->cursor_x = cx;
    grid->cursor_y = cy;
    grid->cursor_style = cursor->visual_style;
    grid->cursor_color = caret;
    grid->fg = color(colors->foreground);
    grid->bg = base;
}

// Borrow the software renderer's current surface. SDL rebinds it on resize.
static SDL_Surface *grid_surface(App *a, SDL_Rect view)
{
    SDL_Surface *s = SDL_GetRenderWindow(a->renderer) ? SDL_GetWindowSurface(a->window) :
        SDL_GetPointerProperty(SDL_GetRendererProperties(a->renderer),SDL_PROP_RENDERER_SURFACE_POINTER,NULL);
    if (!s || SDL_MUSTLOCK(s) || s->pitch <= 0 || view.x+view.w > s->w || view.y+view.h > s->h) return NULL;
    return s;
}

// Return true when the entire window, including its header, was cleared.
bool terminal_draw(App *a, Damage *damage)
{
    Terminal *t = &a->term;
    if (ghostty_render_state_update(t->state,t->vt)) {
        t->grid.valid = false;
        clear_frame(a,a->theme->bg);
        return true;
    }
    GhosttyRenderStateCursor cursor = GHOSTTY_INIT_SIZED(GhosttyRenderStateCursor);
    GhosttyRenderStateColors colors = GHOSTTY_INIT_SIZED(GhosttyRenderStateColors);
    ghostty_render_state_get(t->state,GHOSTTY_RENDER_STATE_DATA_CURSOR,&cursor);
    ghostty_render_state_get(t->state,GHOSTTY_RENDER_STATE_DATA_COLORS,&colors);
    if (a->caret) cursor.visual_style = a->caret->style;
    if (!t->focused) cursor.visual_style = GHOSTTY_CURSOR_STYLE_BLOCK_HOLLOW;
    int cw = a->fonts.cw, ch = a->fonts.ch;
    SDL_Rect view = {t->x,t->y,cw*t->cols,ch*t->rows};
    GhosttyRenderStateDirty dirty = GHOSTTY_RENDER_STATE_DIRTY_FULL;
    ghostty_render_state_get(t->state,GHOSTTY_RENDER_STATE_DATA_DIRTY,&dirty);
    Placements *images = image_placements(a);
    // OSC default colors and reverse video can change without dirty cells.
    if (t->grid.fg != color(colors.foreground) || t->grid.bg != color(colors.background))
        t->grid.valid = false;
    bool direct = damage && !images && !a->settings.open &&
                  view.x+view.w <= a->width && view.y+view.h <= a->height;
    bool full = !direct || !t->grid.valid;
    if (full) clear_frame(a,color(colors.background));
    SDL_Surface *surface = direct ? grid_surface(a,view) : NULL;
    bool redraw = !full && dirty == GHOSTTY_RENDER_STATE_DIRTY_FULL;
    bool scrolling = redraw && dense_grid(t) && scroll_grid(a,surface,&colors);
    if (!scrolling && t->grid.scroll) release_grid(&t->grid);
    if (redraw) {
        t->grid.valid = false;
        if (!scrolling) fill(a,view,color(colors.background));
        damage_add(damage,view);
    }
    // A full-window texture copy costs more than replaying a sparse prompt.
    bool cached = !damage && dense_grid(t) && !images &&
                  dirty != GHOSTTY_RENDER_STATE_DIRTY_FULL && target_grid(a);
    SDL_SetRenderClipRect(a->renderer,&view);
    if (images) {
        draw_images(a,images,GHOSTTY_IMAGE_LAYER_BELOW_BACKGROUND);
        draw_rows(a,&colors,&cursor,BACKGROUNDS,false,NULL);
        draw_images(a,images,GHOSTTY_IMAGE_LAYER_BELOW_TEXT);
        draw_rows(a,&colors,&cursor,GLYPHS,false,NULL);
        draw_images(a,images,GHOSTTY_IMAGE_LAYER_ABOVE_TEXT);
    } else {
        if (surface && (surface->format == SDL_PIXELFORMAT_XRGB8888 ||
                        surface->format == SDL_PIXELFORMAT_ARGB8888)) a->canvas = surface;
        draw_rows(a,&colors,&cursor,BOTH,cached,direct ? damage : NULL);
        a->canvas = NULL;
    }
    images_finish(t,images);
    t->grid.valid = direct || cached;
    if (dense_grid(t)) t->grid.was_dense = true;
    if (cached) {
        SDL_FRect rect;
        SDL_RectToFRect(&view,&rect);
        SDL_SetRenderTarget(a->renderer,NULL);
        SDL_RenderTexture(a->renderer,t->grid.texture,&rect,&rect);
    }
    if (cursor.visible && cursor.viewport_has_value) {
        int x = t->x + cursor.viewport_x*cw, y = t->y + cursor.viewport_y*ch;
        uint32_t c = colors.cursor_has_value ? color(colors.cursor) : a->theme->cursor;
        // Filled blocks already invert the cell behind the glyph in draw_rows.
        if (cursor.visual_style != GHOSTTY_CURSOR_STYLE_BLOCK) {
            SDL_SetRenderClipRect(a->renderer,&view);
            draw_caret(a,cursor.visual_style,(SDL_Rect){x,y,cw,ch},c);
        }
        SDL_SetTextInputArea(a->window,&(SDL_Rect){x,y,cw,ch},0);
    }
    SDL_SetRenderClipRect(a->renderer,NULL);
    ghostty_render_state_clean(t->state);
    return full;
}

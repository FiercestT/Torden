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
    size_t remaining = MIN(raw.len,sizeof(t->title)-1);
    char *out = t->title;
    while (remaining) {
        const char *start = src;
        uint32_t cp = fj_utf8_next(&src,&remaining);
        if (!cp) break;
        if (cp == 0xfffd && src-start == 1) continue;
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
    snprintf(name,sizeof(name),"%s%s",a->title_mode == TITLE_BOTH ? "Torden " : "",t->title);
    fj_set_title(a->window,*t->title ? name : "Torden");
}

static bool report_size(GhosttyTerminal vt, void *ctx, GhosttySizeReportSize *out)
{
    (void)vt;
    App *a = ctx;
    *out = (GhosttySizeReportSize){(uint16_t)a->term.size.rows,(uint16_t)a->term.size.cols,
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
    free(grid->scroll);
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

static void resize_screen(App *a)
{
    Terminal *t = &a->term;
    t->grid.valid = false;
    release_grid(&t->grid);
#ifdef _WIN32
    bool keep_rows = t->size.cols > t->cols && separated_rows(t->vt) && terminal_mode(a,GHOSTTY_MODE_WRAPAROUND);
    GhosttyTerminalModeConfig mode = {GHOSTTY_MODE_WRAPAROUND,false};
    if (keep_rows) ghostty_terminal_set(t->vt,GHOSTTY_TERMINAL_OPT_MODE,&mode);
#endif
    t->cols = t->size.cols;
    t->rows = t->size.rows;
    ghostty_terminal_resize(t->vt,(uint16_t)t->cols,(uint16_t)t->rows,a->fonts.cw,a->fonts.ch);
#ifdef _WIN32
    if (keep_rows) {
        mode.value = true;
        ghostty_terminal_set(t->vt,GHOSTTY_TERMINAL_OPT_MODE,&mode);
    }
#endif
}

static bool resize_pending(const Terminal *t)
{
    return t->cols != t->size.cols || t->rows != t->size.rows;
}

#ifdef _WIN32
// GetConsoleScreenBufferInfo makes ConPTY query and echo the cursor even
// when the application hasn't written anything for the smaller screen.
static bool cursor_exchange(const Terminal *t, const uint8_t *data, size_t len)
{
    if (len == 4 && !memcmp(data,"\033[6n",4)) return true;
    char position[sizeof("\033[65535;65535H")];
    if (len < 6 || len >= sizeof(position) || data[0] != '\033' || data[len-1] != 'H') return false;
    uint16_t x, y;
    if (ghostty_terminal_get(t->vt,GHOSTTY_TERMINAL_DATA_CURSOR_X,&x) ||
        ghostty_terminal_get(t->vt,GHOSTTY_TERMINAL_DATA_CURSOR_Y,&y)) return false;
    int n = snprintf(position,sizeof(position),"\033[%d;%dH",y+1,x+1);
    return len == (size_t)n && !memcmp(data,position,len);
}
#endif

void terminal_write(App *a, const uint8_t *data, size_t len)
{
    Terminal *t = &a->term;
    bool resize = resize_pending(t);
#ifdef _WIN32
    if (resize && cursor_exchange(t,data,len)) resize = false;
#endif
    if (resize) resize_screen(a);
    ghostty_terminal_vt_write(t->vt,data,len);
}

void terminal_resize(App *a)
{
    Terminal *t = &a->term;
    a->dirty = true;
    t->hover = (Hover){0};
    t->grid.valid = false;
    t->x = px(a,12);
    t->y = content_y(a,9);
    int cols = CLAMP((a->width-2*t->x)/a->fonts.cw,2,4096);
    int rows = CLAMP((a->height-t->y-px(a,7))/a->fonts.ch,1,MAX_ROWS);
    GridSize grid = {cols,rows,cols*a->fonts.cw,rows*a->fonts.ch};
    if (cols == t->size.cols && rows == t->size.rows &&
        grid.width == t->size.width && grid.height == t->size.height) return;
    t->size = grid;
    GhosttyMouseEncoderSize size = GHOSTTY_INIT_SIZED(GhosttyMouseEncoderSize);
    size.cell_width = a->fonts.cw;
    size.cell_height = a->fonts.ch;
    size.screen_width = grid.width;
    size.screen_height = grid.height;
    ghostty_mouse_encoder_set(t->mouse,GHOSTTY_MOUSE_ENCODER_OPT_SIZE,&size);
    pty_resize(grid);

    // A TUI may see a shrink and a restore as one resize and only send
    // incremental edits. Notify it immediately, but clip the alternate screen
    // instead of discarding cells until the next write needs the new bounds.
    // In-band resize reports are generated by the VT itself.
    GhosttyTerminalScreen screen;
    if ((cols < t->cols || rows < t->rows) &&
        !ghostty_terminal_get(t->vt,GHOSTTY_TERMINAL_DATA_ACTIVE_SCREEN,&screen) &&
        screen == GHOSTTY_TERMINAL_SCREEN_ALTERNATE &&
        !terminal_mode(a,GHOSTTY_MODE_IN_BAND_SIZE_REPORTS)) return;
    resize_screen(a);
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
        return app_error("Could not initialize libghostty-vt.");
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
    bool symbol, clear_bg;
    RowSpan coverage; // Accumulated across all runs on this row.
    GhosttyStyleFlags flags;
    char bytes[4096];
    size_t len;
} Run;

static void cover(RowSpan *span, int left, int right)
{
    if (left < span->left) span->left = (uint16_t)left;
    if (right > span->right) span->right = (uint16_t)right;
}

static void flush(App *a, Run *run, int y, int next, int caret_x)
{
    if (!run->len) return;
    int x = a->term.x + run->start * a->fonts.cw;
    int width = (run->end - run->start) * a->fonts.cw;
    // A fixed-pitch italic can overhang into unused padding. A proportional
    // glyph must always get exactly its own cells, even at the end of a line.
    if (caret_x >= run->end) next = MIN(next,caret_x);
    int spare = !a->fonts.proportional && !run->symbol && run->bg == a->theme->bg
        ? MAX(0,next-run->end-1) : 0;
    fj_rect bounds = {x,y,width+spare*a->fonts.cw,a->fonts.ch};
    int drawn = grid_text(a,run->font,run->bytes,run->len,bounds,run->fg,run->bg,run->symbol,
                          run->clear_bg ? width : 0);
    int extra = drawn > width ? (drawn-width+a->fonts.cw-1)/a->fonts.cw : 0;
    cover(&run->coverage,run->start,run->end+extra);
    if (run->flags & GHOSTTY_STYLE_UNDERLINE_MASK)
        line(a,x,y+a->fonts.ch-2,x+width-1,y+a->fonts.ch-2,run->fg);
    if (run->flags & GHOSTTY_STYLE_FLAG_STRIKETHROUGH)
        line(a,x,y+a->fonts.ch/2,x+width-1,y+a->fonts.ch/2,run->fg);
    run->len = 0;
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

static bool scroll_grid(App *a, fj_surface *surface, const GhosttyRenderStateColors *colors)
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
        s = calloc(1,bytes);
        if (!s) return false;
        t->grid.scroll = s;
    } else if (memcmp(s->palette,colors->palette,sizeof(s->palette))) {
        memset(s->counts,0,sizeof(s->counts));
    } else {
        // The surface already contains the last frame. Slide its scanlines
        // (including the uniform side margins) and matching snapshots together.
        int src = MAX(delta,0), dst = MAX(-delta,0);
        int rows = t->rows - abs(delta);
        uint8_t *pixels = (uint8_t *)surface->pixels + (size_t)t->y * surface->pitch;
        memmove(pixels + dst*stride,pixels + src*stride,rows*stride);
        memmove(s->cells + dst*t->cols,s->cells + src*t->cols,rows*t->cols*sizeof(*s->cells));
        memmove(s->counts + dst,s->counts + src,rows*sizeof(*s->counts));
        memset(s->counts + (delta > 0 ? rows : 0),0,abs(delta)*sizeof(*s->counts));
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
    // Drop dense text caches when the screen settles back to a prompt.
    if (t->grid.was_dense && !dense_grid(t)) {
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

// Collapse identical blanks in the same row, stopping before the cursor.
// A grapheme may refer to additional data outside the raw cell.
static int blank_end(Terminal *t, const GhosttyCell *cells, int x, int limit)
{
    int next = x+1;
    if (next >= limit || cells[next] != cells[x]) return next;
    GhosttyCellContentTag tag;
    if (ghostty_cell_get(cells[x],GHOSTTY_CELL_DATA_CONTENT_TAG,&tag) ||
        tag == GHOSTTY_CELL_CONTENT_CODEPOINT_GRAPHEME) return next;
    if (tag == GHOSTTY_CELL_CONTENT_CODEPOINT) {
        uint32_t cp;
        if (ghostty_cell_get(cells[x],GHOSTTY_CELL_DATA_CODEPOINT,&cp) || (cp && cp != ' ')) return next;
    }
    int end = next+1;
    while (end < limit && cells[end] == cells[x]) ++end;
    return ghostty_render_state_row_cells_select(t->cells,(uint16_t)(end-1)) ? next : end;
}

static void draw_rows(App *a, const GhosttyRenderStateColors *colors,
                      const GhosttyRenderStateCursor *cursor, Pass pass, Damage *damage)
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
    int row = -1, painted = 0, rows = MIN(t->rows,t->size.rows);
    Run run = {0};
    while (ghostty_render_state_row_iterator_next(t->row)) {
        if (++row >= rows) break;
        if (row == t->rows/2)
            ghostty_render_state_row_get(t->row,GHOSTTY_RENDER_STATE_ROW_DATA_ID,&grid->middle);
        int y = t->y + row*ch;
        int caret_x = row == cy ? cx : -1;
        GhosttyRenderStateRowSelection sel = GHOSTTY_INIT_SIZED(GhosttyRenderStateRowSelection);
        if (ghostty_render_state_row_get(t->row,GHOSTTY_RENDER_STATE_ROW_DATA_SELECTION,&sel))
            sel.start_x = UINT16_MAX;
        if (damage) {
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
                    // The scanlines came from a different row.
                    grid->rows[row].coverage = (RowSpan){0,(uint16_t)t->cols};
                    grid->rows[row].painted = scroll->counts[row]-1;
                    painted += grid->rows[row].painted;
                    continue;
                }
            }
            fj_rect strip = {t->x,y,cw*t->cols,ch};
            // Keep overhanging glyphs out of neighboring cached rows.
            fj_clip(a->canvas,&strip);
            RowSpan old = grid->rows[row].coverage;
            if (scroll) fill(a,strip,base);
            else if (grid->valid && old.left < old.right)
                fill(a,(fj_rect){t->x+old.left*cw,y,(old.right-old.left)*cw,ch},base);
        }
        run.coverage = (RowSpan){(uint16_t)t->cols,0};
        if (caret_x >= 0) cover(&run.coverage,caret_x,caret_x+1);
        // A plain log row needs no per-cell style lookups. Erased cells
        // can still carry their own background, independently of styling.
        GhosttyRow raw;
        bool styled = true;
        if (!ghostty_render_state_row_get(t->row,GHOSTTY_RENDER_STATE_ROW_DATA_RAW,&raw))
            ghostty_row_get(raw,GHOSTTY_ROW_DATA_STYLED,&styled);
        bool cells = !ghostty_render_state_row_get(t->row,GHOSTTY_RENDER_STATE_ROW_DATA_CELLS,&t->cells);
        GhosttyCellsView view = {0};
        if (sel.start_x != UINT16_MAX ||
            ghostty_render_state_row_get(t->row,GHOSTTY_RENDER_STATE_ROW_DATA_CELLS_RAW,&view) ||
            view.len != (size_t)t->cols) view.ptr = NULL;
        int col = 0, used = 0;
        GhosttyStyle style = {0};
        while (cells && ghostty_render_state_row_cells_next(t->cells)) {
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
            if (view.ptr && x != caret_x && !(style.flags &
                (GHOSTTY_STYLE_UNDERLINE_MASK | GHOSTTY_STYLE_FLAG_STRIKETHROUGH)))
                col = blank_end(t,view.ptr,x,x < caret_x ? caret_x : t->cols);
            // A text run can span a space with a different background.
            if (paper != base) {
                cover(&run.coverage,x,col);
                run.clear_bg = false;
                if (pass != GLYPHS) fill(a,(fj_rect){t->x+x*cw,y,(col-x)*cw,ch},paper);
            }
            if (col > x+1 || pass == BACKGROUNDS) continue;
            uint8_t bytes[256];
            GhosttyBuffer buf = {.ptr=bytes,.cap=sizeof(bytes)};
            if (style.flags & GHOSTTY_STYLE_FLAG_INVISIBLE) continue;
            GhosttyResult result = CELL(GRAPHEMES_UTF8,&buf);
            if (result == GHOSTTY_OUT_OF_SPACE) {
                // A long combining sequence must not make the base letter vanish.
                GhosttyCell cell;
                uint32_t base_cp;
                if (CELL(RAW,&cell) || ghostty_cell_get(cell,GHOSTTY_CELL_DATA_CODEPOINT,&base_cp) ||
                    !base_cp || base_cp > 0x10ffff) continue;
                buf.len = fj_utf8_encode(base_cp,(char *)bytes);
            } else if (result || !buf.len) continue;
            if (buf.len == 1 && bytes[0] == ' ' && !(style.flags &
                (GHOSTTY_STYLE_UNDERLINE_MASK | GHOSTTY_STYLE_FLAG_STRIKETHROUGH))) continue;
            ++used;
            int span = 1;
            uint32_t cp = bytes[0];
            if (bytes[0] >= 128) {
                const char *str = (const char *)bytes;
                size_t remaining = buf.len;
                cp = fj_utf8_next(&str,&remaining);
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
                cover(&run.coverage,x,x+1);
                draw_cell_graphic(a,cp,(fj_rect){t->x+x*cw,y,cw,ch},ink,paper);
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
                // Only direct rendering clears and clips each row separately.
                run.clear_bg = damage && paper == base;
            } else if (run.end < x) run.bytes[run.len++] = ' ';
            memcpy(run.bytes+run.len,bytes,buf.len);
            run.len += buf.len;
            run.end = x + span;
        }
        flush(a,&run,y,t->cols,caret_x);
        if (damage) {
            // Include erased ink as well as the new content. Two distant
            // narrow edits need not submit the whole width of the window.
            RowSpan changed = grid->rows[row].coverage;
            grid->rows[row].coverage = run.coverage;
            if (grid->valid) {
                cover(&changed,run.coverage.left,run.coverage.right);
                if (changed.left < changed.right)
                    damage_add(damage,(fj_rect){t->x+changed.left*cw,y,(changed.right-changed.left)*cw,ch});
            }
        }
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

// A full erase can arrive on its own or with the first few lines of a
// repaint. Check the parsed cells so escapes split across reads work too.
static bool erased_row(GhosttyCellsView cells)
{
    for (size_t i=1; i<cells.len; ++i)
        if (cells.ptr[i] != cells.ptr[0]) return false;
    GhosttyCellContentTag kind;
    bool text, styled;
    return !ghostty_cell_get(cells.ptr[0],GHOSTTY_CELL_DATA_CONTENT_TAG,&kind) &&
           kind == GHOSTTY_CELL_CONTENT_CODEPOINT &&
           !ghostty_cell_get(cells.ptr[0],GHOSTTY_CELL_DATA_HAS_TEXT,&text) && !text &&
           !ghostty_cell_get(cells.ptr[0],GHOSTTY_CELL_DATA_HAS_STYLING,&styled) && !styled;
}

static bool clearing(Terminal *t)
{
    if (ghostty_render_state_get(t->state,GHOSTTY_RENDER_STATE_DATA_ROW_ITERATOR,&t->row)) return false;
    int row = 0, empty = 0, erased = 0;
    while (ghostty_render_state_row_iterator_next(t->row)) {
        GhosttyCellsView cells;
        if (row >= t->rows ||
            ghostty_render_state_row_get(t->row,GHOSTTY_RENDER_STATE_ROW_DATA_CELLS_RAW,&cells) ||
            !cells.ptr || cells.len != (size_t)t->cols) return false;
        if (erased_row(cells)) {
            RowSpan old = t->grid.rows[row].coverage;
            ++empty;
            erased += old.left < old.right;
        } else empty = erased = 0;
        ++row;
    }
    // A short blank margin is normal. Hold a completely cleared display
    // or a trailing gap that just removed at least a quarter of the rows.
    if (row != t->rows || !erased) return false;
    if (empty != row && (erased < MAX(2,(row+3)/4) || ticks() < t->input_until)) return false;
    return !ghostty_render_state_get(t->state,GHOSTTY_RENDER_STATE_DATA_IMAGE_ITERATOR,&t->images) &&
           !ghostty_render_state_image_iterator_next(t->images);
}

// Decide before borrowing the framebuffer. The previous pixels stay intact
// until the replacement arrives, or the original deadline expires.
bool terminal_update(App *a)
{
    Terminal *t = &a->term;
    uint64_t deadline = t->clear_until_ns;
    t->clear_until_ns = 0;
    if (ghostty_render_state_update(t->state,t->vt)) {
        t->grid.valid = false;
        return false;
    }
    GhosttyRenderStateDirty dirty;
    if (t->grid.valid && !a->settings.open && !a->notice && !t->sync_start &&
        (deadline || (!ghostty_render_state_get(t->state,GHOSTTY_RENDER_STATE_DATA_DIRTY,&dirty) &&
                      dirty == GHOSTTY_RENDER_STATE_DIRTY_FULL)) && clearing(t)) {
        uint64_t now = fj_time_ns();
        if (!deadline) deadline = now + 3000000;
        if (now < deadline) t->clear_until_ns = deadline;
    }
    // Updating the render state consumed changes that we have yet to draw.
    if (deadline && !t->clear_until_ns) t->grid.valid = false;
    return true;
}

// Return true when the entire window, including its header, was cleared.
bool terminal_draw(App *a, Damage *damage)
{
    Terminal *t = &a->term;
    GhosttyRenderStateCursor cursor = GHOSTTY_INIT_SIZED(GhosttyRenderStateCursor);
    GhosttyRenderStateColors colors = GHOSTTY_INIT_SIZED(GhosttyRenderStateColors);
    ghostty_render_state_get(t->state,GHOSTTY_RENDER_STATE_DATA_CURSOR,&cursor);
    ghostty_render_state_get(t->state,GHOSTTY_RENDER_STATE_DATA_COLORS,&colors);
    if (a->caret) cursor.visual_style = a->caret->style;
    if (!t->focused) cursor.visual_style = GHOSTTY_CURSOR_STYLE_BLOCK_HOLLOW;
    int cw = a->fonts.cw, ch = a->fonts.ch;
    fj_rect view = {t->x,t->y,t->size.width,t->size.height};
    GhosttyRenderStateDirty dirty = GHOSTTY_RENDER_STATE_DIRTY_FULL;
    ghostty_render_state_get(t->state,GHOSTTY_RENDER_STATE_DATA_DIRTY,&dirty);
    Placements *images = image_placements(a);
    // OSC default colors and reverse video can change without dirty cells.
    if (t->grid.fg != color(colors.foreground) || t->grid.bg != color(colors.background))
        t->grid.valid = false;
    // The cached strips and scroll copies require the entire VT grid to fit.
    bool direct = !images && !a->settings.open && !a->notice && !resize_pending(t) &&
                  view.x+view.w <= a->width && view.y+view.h <= a->height;
    bool full = !direct || !t->grid.valid;
    if (full) clear_frame(a,color(colors.background));
    bool redraw = !full && dirty == GHOSTTY_RENDER_STATE_DIRTY_FULL;
    bool scrolling = redraw && dense_grid(t) && scroll_grid(a,a->canvas,&colors);
    if (!scrolling && t->grid.scroll) release_grid(&t->grid);
    if (redraw) {
        t->grid.valid = false;
        if (!scrolling) fill(a,view,color(colors.background));
        damage_add(damage,view);
    }
    fj_clip(a->canvas,&view);
    if (images) {
        draw_images(a,images,GHOSTTY_IMAGE_LAYER_BELOW_BACKGROUND);
        draw_rows(a,&colors,&cursor,BACKGROUNDS,NULL);
        draw_images(a,images,GHOSTTY_IMAGE_LAYER_BELOW_TEXT);
        draw_rows(a,&colors,&cursor,GLYPHS,NULL);
        draw_images(a,images,GHOSTTY_IMAGE_LAYER_ABOVE_TEXT);
    } else {
        draw_rows(a,&colors,&cursor,BOTH,direct ? damage : NULL);
    }
    images_finish(t,images);
    t->grid.valid = direct;
    if (dense_grid(t)) t->grid.was_dense = true;
    if (cursor.visible && cursor.viewport_has_value) {
        int x = t->x + cursor.viewport_x*cw, y = t->y + cursor.viewport_y*ch;
        uint32_t c = colors.cursor_has_value ? color(colors.cursor) : a->theme->cursor;
        // Filled blocks already invert the cell behind the glyph in draw_rows.
        if (cursor.visual_style != GHOSTTY_CURSOR_STYLE_BLOCK) {
            fj_clip(a->canvas,&view);
            draw_caret(a,cursor.visual_style,(fj_rect){x,y,cw,ch},c);
        }
        fj_set_text_rect(a->window,(fj_rect){x,y,cw,ch});
    }
    fj_clip(a->canvas,NULL);
    ghostty_render_state_clean(t->state);
    return full;
}

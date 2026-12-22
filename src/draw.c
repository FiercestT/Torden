#include "torden.h"

void clear_frame(App *a, uint32_t c)
{
    fj_clip(a->canvas,NULL);
    fj_fill(a->canvas,a->canvas->clip,c);
}

// Rows arrive top to bottom. Combine neighboring strips and bound the
// number of copies even when every other row changes.
void damage_add(Damage *damage, fj_rect rect)
{
    if (damage->count) {
        fj_rect *last = &damage->rects[damage->count-1];
        if (damage->count == COUNT(damage->rects) || last->y+last->h == rect.y) {
            int right = MAX(last->x+last->w,rect.x+rect.w);
            int bottom = MAX(last->y+last->h,rect.y+rect.h);
            last->x = MIN(last->x,rect.x);
            last->y = MIN(last->y,rect.y);
            last->w = right-last->x;
            last->h = bottom-last->y;
            return;
        }
    }
    damage->rects[damage->count++] = rect;
}

void fill(App *a, fj_rect rect, uint32_t c)
{
    fj_fill(a->canvas,rect,c);
}

void line(App *a, int x, int y, int x2, int y2, uint32_t c)
{
    fj_line(a->canvas,x,y,x2,y2,c);
}

int header_action(const App *a)
{
    if (a->my < 0 || a->my >= content_y(a,0) || a->mx < 0 || a->mx >= a->width) return -1;
    int button = (a->width - 1 - a->mx) / px(a,HEADER_BUTTON_WIDTH);
    return button < HEADER_BUTTONS ? button : -1;
}

void header_click(App *a, int button)
{
    switch (button) {
    case 0: a->running = false; break;
    case 1:
        fj_set_state(a->window,a->maximized ? FJ_NORMAL : FJ_MAXIMIZED);
        break;
    case 2: fj_set_state(a->window,FJ_MINIMIZED); break;
    case 3: toggle_settings(a); break;
    }
}

void draw_caret(App *a, GhosttyCursorStyle style, fj_rect r, uint32_t c)
{
    int stroke = MIN(px(a,2),MIN(r.w,r.h));
    if (style == GHOSTTY_CURSOR_STYLE_BLOCK_HOLLOW) {
        int right = r.x+r.w-1, bottom = r.y+r.h-1;
        line(a,r.x,r.y,right,r.y,c);
        line(a,r.x,bottom,right,bottom,c);
        line(a,r.x,r.y,r.x,bottom,c);
        line(a,right,r.y,right,bottom,c);
        return;
    }
    if (style == GHOSTTY_CURSOR_STYLE_BAR) r.w = stroke;
    if (style == GHOSTTY_CURSOR_STYLE_UNDERLINE) {
        r.y += r.h-stroke;
        r.h = stroke;
    }
    fill(a,r,c);
}

static void draw_header(App *a, int hover)
{
    int h = px(a, HEADER_HEIGHT), w = px(a, HEADER_BUTTON_WIDTH), mid = h / 2;
    uint32_t fg = a->theme->fg, bg = a->theme->bg;
    int icon = px(a, 16);
    fj_rect logo = {px(a,9),mid-icon/2,icon,icon};
    fj_blit(a->canvas,logo,a->logo,NULL,0xffffff,FJ_LINEAR);
    int title_x = px(a,29);
    if (a->wordmark && (a->title_mode == TITLE_BOTH || a->title_mode == TITLE_TORDEN)) {
        fj_rect title = {title_x,(h-a->wordmark->h)/2,a->wordmark->w,a->wordmark->h};
        fj_blit(a->canvas,title,a->wordmark,NULL,fg,FJ_NEAREST);
        title_x += a->wordmark->w + px(a,10);
    }
    if (*a->term.title) {
        int right = a->width - HEADER_BUTTONS*w - px(a,8);
        fj_rect bounds = {title_x,0,right-title_x,h};
        clipped_text(a,a->term.title,title_x,bounds,blend(bg,fg,65),true);
    }
    for (int i = 0; i < HEADER_BUTTONS; ++i) {
        int left = a->width - (i+1)*w, cx = left + w/2, r = px(a, 4);
        uint32_t c = fg;
        uint32_t base = bg;
        if (hover == i || (i == 3 && a->settings.open)) {
            base = i ? blend(bg,fg,13) : 0xd73547;
            fill(a, (fj_rect){left,0,w,h}, base);
            if (!i) c = 0xffffff;
        }
        switch (i) {
        case 0:
            line(a, cx-r, mid-r, cx+r, mid+r, c);
            line(a, cx+r, mid-r, cx-r, mid+r, c);
            break;
        case 1: {
            bool max = a->maximized;
            int off = max ? px(a, 2) : 0;
            if (max) {
                line(a, cx-r+off, mid-r, cx+r, mid-r, c);
                line(a, cx+r, mid-r, cx+r, mid+r-off, c);
            }
            int x = cx-r, y = mid-r+off, side = 2*r-off;
            line(a,x,y,x+side,y,c);
            line(a,x,y+side,x+side,y+side,c);
            line(a,x,y,x,y+side,c);
            line(a,x+side,y,x+side,y+side,c);
            break;
        }
        case 2: line(a, cx-r, mid, cx+r, mid, c); break;
        case 3: {
            // Sample one quadrant at 4x4 and mirror it around the gear's center.
            int radius = px(a, 8);
            for (int y = 0; y < radius; ++y) for (int x = 0; x < radius; ++x) {
                unsigned hits = 0;
                for (int s = 0; s < 16; ++s) {
                    float u = (x + (s % 4 + .5f) / 4) / a->scale;
                    float v = (y + (s / 4 + .5f) / 4) / a->scale;
                    float d = u*u + v*v;
                    if ((d > 3 && d < 9) || (d > 19 && d < 32) ||
                        (d >= 32 && d < 51 && cosf(8 * atan2f(v,u)) > .30f)) ++hits;
                }
                if (hits) {
                    uint32_t ink = blend(base,c,hits*100/16);
                    fill(a,(fj_rect){cx-x-1,mid-y-1,1,1},ink);
                    fill(a,(fj_rect){cx+x,mid-y-1,1,1},ink);
                    fill(a,(fj_rect){cx-x-1,mid+y,1,1},ink);
                    fill(a,(fj_rect){cx+x,mid+y,1,1},ink);
                }
            }
            break;
        }
        }
    }
}

void draw_frame(App *a)
{
    bool ready = terminal_update(a);
    if (a->term.clear_until_ns) return;
    a->canvas = fj_frame(a->window);
    if (!a->canvas) { app_error("%s",fj_error()); a->running = false; return; }
    bool title_changed = a->term.title_pending;
    if (title_changed) terminal_update_title(a);
    Damage damage = {0};
    bool full = true;
    if (ready) full = terminal_draw(a,&damage);
    else clear_frame(a,a->theme->bg);
    int hover = header_action(a);
    if (!a->hide_titlebar && (full || title_changed || hover != a->header_hover)) {
        if (!full) {
            fj_rect bar = {0,0,a->width,px(a,HEADER_HEIGHT)};
            fill(a,bar,a->term.grid.bg);
            damage_add(&damage,bar);
        }
        draw_header(a,hover);
    }
    a->header_hover = hover;
    if (a->settings.open) draw_settings(a);
    if (a->notice) draw_notice(a);
    a->dirty = false;
    /* The zero-initialized first rectangle is empty on a no-op frame. */
    if (!fj_present(a->window,damage.rects,full ? 0 : MAX(1,damage.count))) {
        app_error("%s",fj_error());
        a->running = false;
    }
    a->canvas = NULL;
}

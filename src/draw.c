#include "torden.h"

static void ink(App *a, uint32_t c)
{
    SDL_SetRenderDrawColor(a->renderer, (Uint8)(c >> 16), (Uint8)(c >> 8), (Uint8)c, 255);
}

void clear_frame(App *a, uint32_t c)
{
    ink(a,c);
    SDL_RenderClear(a->renderer);
}

// Rows arrive top to bottom. Combine neighboring strips and bound the
// number of copies even when every other row changes.
void damage_add(Damage *damage, SDL_Rect rect)
{
    if (damage->count) {
        SDL_Rect *last = &damage->rects[damage->count-1];
        if (damage->count == COUNT(damage->rects) || last->y+last->h == rect.y) {
            SDL_GetRectUnion(last,&rect,last);
            return;
        }
    }
    damage->rects[damage->count++] = rect;
}

void fill(App *a, SDL_Rect rect, uint32_t c)
{
    SDL_FRect r;
    SDL_RectToFRect(&rect, &r);
    ink(a, c);
    SDL_RenderFillRect(a->renderer, &r);
}

void line(App *a, int x, int y, int x2, int y2, uint32_t c)
{
    ink(a, c);
    SDL_RenderLine(a->renderer, (float)x, (float)y, (float)x2, (float)y2);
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
        if (SDL_GetWindowFlags(a->window) & SDL_WINDOW_MAXIMIZED) SDL_RestoreWindow(a->window);
        else SDL_MaximizeWindow(a->window);
        break;
    case 2: SDL_MinimizeWindow(a->window); break;
    case 3: toggle_settings(a); break;
    }
}

void draw_caret(App *a, GhosttyCursorStyle style, SDL_Rect r, uint32_t c)
{
    int stroke = SDL_min(px(a,2),SDL_min(r.w,r.h));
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
    SDL_FRect logo = {(float)px(a, 9), (float)(mid-icon/2), (float)icon, (float)icon};
    SDL_RenderTexture(a->renderer, a->logo, NULL, &logo);
    int title_x = px(a,29);
    if (a->wordmark && (a->title_mode == TITLE_BOTH || a->title_mode == TITLE_TORDEN)) {
        SDL_FRect title = {(float)title_x, (float)((h-a->wordmark->h)/2),
                           (float)a->wordmark->w, (float)a->wordmark->h};
        SDL_SetTextureColorMod(a->wordmark,(Uint8)(fg>>16),(Uint8)(fg>>8),(Uint8)fg);
        SDL_RenderTexture(a->renderer,a->wordmark,NULL,&title);
        title_x += a->wordmark->w + px(a,10);
    }
    if (*a->term.title) {
        int right = a->width - HEADER_BUTTONS*w - px(a,8);
        SDL_Rect bounds = {title_x,0,right-title_x,h};
        clipped_text(a,a->term.title,title_x,bounds,blend(bg,fg,65),true);
    }
    for (int i = 0; i < HEADER_BUTTONS; ++i) {
        int left = a->width - (i+1)*w, cx = left + w/2, r = px(a, 4);
        uint32_t c = fg;
        uint32_t base = bg;
        if (hover == i || (i == 3 && a->settings.open)) {
            base = i ? blend(bg,fg,13) : 0xd73547;
            fill(a, (SDL_Rect){left,0,w,h}, base);
            if (!i) c = 0xffffff;
        }
        switch (i) {
        case 0:
            line(a, cx-r, mid-r, cx+r, mid+r, c);
            line(a, cx+r, mid-r, cx-r, mid+r, c);
            break;
        case 1: {
            bool max = (SDL_GetWindowFlags(a->window) & SDL_WINDOW_MAXIMIZED) != 0;
            int off = max ? px(a, 2) : 0;
            if (max) {
                line(a, cx-r+off, mid-r, cx+r, mid-r, c);
                line(a, cx+r, mid-r, cx+r, mid+r-off, c);
            }
            ink(a, c);
            SDL_FRect box = {(float)(cx-r), (float)(mid-r+off), (float)(2*r+1-off), (float)(2*r+1-off)};
            SDL_RenderRect(a->renderer, &box);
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
                        (d >= 32 && d < 51 && SDL_cosf(8 * SDL_atan2f(v,u)) > .30f)) ++hits;
                }
                if (hits) {
                    ink(a,blend(base,c,hits*100/16));
                    float x1 = (float)(cx-x-1), x2 = (float)(cx+x);
                    float y1 = (float)(mid-y-1), y2 = (float)(mid+y);
                    SDL_RenderPoints(a->renderer,(SDL_FPoint[]){{x1,y1},{x2,y1},{x1,y2},{x2,y2}},4);
                }
            }
            break;
        }
        }
    }
}

void draw_frame(App *a)
{
    bool title_changed = a->term.title_pending;
    if (title_changed) terminal_update_title(a);
    Damage damage = {0};
    bool full = terminal_draw(a,a->surface ? &damage : NULL);
    int hover = header_action(a);
    if (!a->hide_titlebar && (full || title_changed || hover != a->header_hover)) {
        if (!full) {
            SDL_Rect bar = {0,0,a->width,px(a,HEADER_HEIGHT)};
            fill(a,bar,a->term.grid.bg);
            damage_add(&damage,bar);
        }
        draw_header(a,hover);
    }
    a->header_hover = hover;
    if (a->settings.open) draw_settings(a);
    a->dirty = false;
    if (!a->surface) {
        SDL_RenderPresent(a->renderer);
        return;
    }
    // SDL's software renderer owns the window surface, including rebinding
    // it on resize. Finish its drawing before publishing the changed strips.
    bool ok = SDL_FlushRenderer(a->renderer);
    if (ok && full) ok = SDL_UpdateWindowSurface(a->window);
    else if (ok && damage.count) ok = SDL_UpdateWindowSurfaceRects(a->window,damage.rects,damage.count);
    if (!ok) {
        a->surface = false;
        a->term.grid.valid = false;
        a->dirty = true;
    }
}

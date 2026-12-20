#include "torden.h"
#include <SDL3/SDL_main.h>
#ifdef _WIN32
#include <windows.h>
#endif

static SDL_HitTestResult SDLCALL hit_test(SDL_Window *window, const SDL_Point *point, void *ctx)
{
    App *a = ctx;
    float density = SDL_GetWindowPixelDensity(window);
    int x = (int)(point->x*density), y = (int)(point->y*density);
    if (!(SDL_GetWindowFlags(window) & SDL_WINDOW_MAXIMIZED)) {
        int edge = px(a,4);
        bool left = x < edge, right = x >= a->width-edge;
        if (y < edge) return left ? SDL_HITTEST_RESIZE_TOPLEFT :
            right ? SDL_HITTEST_RESIZE_TOPRIGHT : SDL_HITTEST_RESIZE_TOP;
        if (y >= a->height-edge) return left ? SDL_HITTEST_RESIZE_BOTTOMLEFT :
            right ? SDL_HITTEST_RESIZE_BOTTOMRIGHT : SDL_HITTEST_RESIZE_BOTTOM;
        if (left) return SDL_HITTEST_RESIZE_LEFT;
        if (right) return SDL_HITTEST_RESIZE_RIGHT;
    }
    if (y < content_y(a,0) && x < a->width - HEADER_BUTTONS*px(a,HEADER_BUTTON_WIDTH))
        return SDL_HITTEST_DRAGGABLE;
    return SDL_HITTEST_NORMAL;
}

static void set_window_scale(App *a, float scale)
{
    a->scale = scale;
    float units = scale / SDL_GetWindowPixelDensity(a->window);
    SDL_SetWindowMinimumSize(a->window,(int)(400*units),(int)(260*units));
}

static bool init(App *a, const char *directory)
{
#ifdef _WIN32
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
#endif
    SDL_SetAppMetadata("Torden",TORDEN_VERSION,"dev.torden.terminal");
    SDL_SetHint(SDL_HINT_MOUSE_AUTO_CAPTURE,"0");
    SDL_SetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH,"1");
#ifdef __linux__
    // Torden draws its own title bar. Skip libdecor and its GTK plugin on Wayland.
    SDL_SetHintWithPriority(SDL_HINT_VIDEO_WAYLAND_ALLOW_LIBDECOR,"0",SDL_HINT_DEFAULT);
#endif
    if (!SDL_Init(SDL_INIT_VIDEO)) return false;
    if (directory) {
        SDL_PathInfo info;
        if (!SDL_GetPathInfo(directory,&info) || info.type != SDL_PATHTYPE_DIRECTORY)
            return SDL_SetError("Cannot open folder: %s",directory);
    }
    system_shells(&a->shells);
    if (!a->shells.count) return SDL_SetError("No usable shell was found.");
    if (!fonts_init(a)) return false;
    settings_load(a);
    SDL_Rect area;
    if (SDL_GetDisplayUsableBounds(SDL_GetPrimaryDisplay(),&area) && area.w > 0 && area.h > 0) {
        a->normal_w = SDL_min(a->normal_w,area.w);
        a->normal_h = SDL_min(a->normal_h,area.h);
    }
    SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_BORDERLESS |
                            SDL_WINDOW_HIDDEN | SDL_WINDOW_HIGH_PIXEL_DENSITY;
    if (a->maximized) flags |= SDL_WINDOW_MAXIMIZED;
    a->window = SDL_CreateWindow("Torden",a->normal_w,a->normal_h,flags);
    if (!a->window) return false;
    // X11 can present a CPU framebuffer directly but may default to a texture.
    if (!SDL_strcmp(SDL_GetCurrentVideoDriver(),"x11"))
        SDL_SetHintWithPriority(SDL_HINT_FRAMEBUFFER_ACCELERATION,"0",SDL_HINT_DEFAULT);
    const char *driver = SDL_GetHint(SDL_HINT_RENDER_DRIVER);
    if (!driver || !*driver) a->renderer = SDL_CreateRenderer(a->window,SDL_SOFTWARE_RENDERER);
    if (!a->renderer) a->renderer = SDL_CreateRenderer(a->window,NULL);
    if (!a->renderer) return false;
    int vsync = 0;
    a->surface = !SDL_strcmp(SDL_GetRendererName(a->renderer),SDL_SOFTWARE_RENDERER) &&
                 SDL_WindowHasSurface(a->window) && SDL_GetRenderVSync(a->renderer,&vsync) && !vsync;
    set_window_scale(a,SDL_max(1.f,SDL_GetWindowDisplayScale(a->window)));
    SDL_Surface *icon = read_icon();
    if (!icon) return SDL_SetError("Torden.png could not be loaded.");
    SDL_SetWindowIcon(a->window,icon);
    // Reduce in steps to retain the diagonal edges at title-bar scale.
    while (icon->w > 16) {
        SDL_Surface *small = SDL_ScaleSurface(icon,icon->w/2,icon->h/2,SDL_SCALEMODE_LINEAR);
        if (!small) break;
        SDL_DestroySurface(icon);
        icon = small;
    }
    a->logo = SDL_CreateTextureFromSurface(a->renderer,icon);
    SDL_DestroySurface(icon);
    if (!a->logo) return false;
    a->arrow = SDL_GetDefaultCursor();
    a->ibeam = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_TEXT);
    SDL_GetWindowSizeInPixels(a->window,&a->width,&a->height);
    if (!font_select(a,a->fonts.current,a->fonts.size) && !font_select(a,0,12))
        return SDL_SetError("Cannot load JetBrains Mono.");
    if (!terminal_init(a)) return false;
    SDL_SetWindowHitTest(a->window,hit_test,a);
    host_window(a);
    a->shells.active = shell_index(&a->shells);
    if (!pty_open(grid_size(a),&a->shells.items[a->shells.active],directory)) return false;
    a->running = a->dirty = true;
    SDL_ShowWindow(a->window);
    SDL_StartTextInput(a->window);
    return true;
}

static void update_pointer(App *a)
{
    // Mouse-aware programs own the interaction; the I-beam is for local
    // text selection. Re-evaluate on mode changes even if the mouse is still.
    SDL_Cursor *cursor = a->arrow;
    if (a->my >= content_y(a,0) && !a->settings.open) {
        bool tracking = false;
        GhosttyTerminalScreen screen = GHOSTTY_TERMINAL_SCREEN_PRIMARY;
        GhosttyMouseShape shape = GHOSTTY_MOUSE_SHAPE_TEXT;
        ghostty_terminal_get(a->term.vt,GHOSTTY_TERMINAL_DATA_MOUSE_TRACKING,&tracking);
        if (!tracking && (a->term.hover.len || a->term.hover.pending)) a->term.hover = (Hover){0};
        ghostty_terminal_get(a->term.vt,GHOSTTY_TERMINAL_DATA_ACTIVE_SCREEN,&screen);
        ghostty_terminal_get(a->term.vt,GHOSTTY_TERMINAL_DATA_MOUSE_SHAPE,&shape);
        if (a->term.selecting || (SDL_GetModState() & SDL_KMOD_SHIFT) ||
            (!tracking && screen == GHOSTTY_TERMINAL_SCREEN_PRIMARY && shape == GHOSTTY_MOUSE_SHAPE_TEXT))
            cursor = a->ibeam;
    }
    if (cursor && SDL_GetCursor() != cursor) SDL_SetCursor(cursor);
}

static void sync_window_size(App *a)
{
    int w, h;
    if (!SDL_GetWindowSizeInPixels(a->window,&w,&h) || w <= 0 || h <= 0) return;
    float scale = SDL_max(1.f,SDL_GetWindowDisplayScale(a->window));
    if (w == a->width && h == a->height && scale == a->scale) return;
    a->width = w;
    a->height = h;
    if (scale != a->scale) {
        set_window_scale(a,scale);
        if (font_select(a,a->fonts.current,a->fonts.size)) return;
    }
    terminal_resize(a);
}

static void present(App *a, bool bulk)
{
    if (!a->dirty || !a->running) return;
    // Coalesce intermediate repaints during output floods. Interactive
    // echoes, live resizes and the first quiet interval bypass this limit.
    Uint64 now = SDL_GetTicks();
    if (bulk && now - a->term.last_present < 8) return;
    if (terminal_mode(a,GHOSTTY_MODE_SYNCHRONIZED_OUTPUT)) {
        if (!a->term.sync_start) a->term.sync_start = now;
        if (now-a->term.sync_start < 150) return;
    } else a->term.sync_start = 0;
    draw_frame(a);
    a->term.last_present = SDL_GetTicks();
}

// Windows and Cocoa run their own modal loops during live resizing.
// SDL sends live exposes on the main thread before polling can resume.
static bool SDLCALL live_resize(void *ctx, SDL_Event *event)
{
    if (event->type != SDL_EVENT_WINDOW_EXPOSED || event->window.data1 != 1) return true;
    App *a = ctx;
    if (!a->running || event->window.windowID != SDL_GetWindowID(a->window)) return true;
    a->term.grid.valid = false;
    a->dirty = true;
    sync_window_size(a);
    pty_drain(a);
    present(a,false);
    return true;
}

static void handle(App *a, SDL_Event *e)
{
    switch (e->type) {
    case SDL_EVENT_QUIT:
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
        a->running = false;
        return;
    case SDL_EVENT_USER: return;
    case SDL_EVENT_USER+1:
        terminal_cancel_drag(a);
        return;
#ifndef _WIN32
    case SDL_EVENT_USER+2:
        collect_shells(&a->shells);
        if (a->settings.open) a->dirty = true;
        return;
#endif
    case SDL_EVENT_WINDOW_FOCUS_LOST:
    case SDL_EVENT_WINDOW_MINIMIZED:
        terminal_cancel_drag(a);
        terminal_focus(a,false);
        a->shortcuts = (ShortcutState){0};
        a->settings = (Settings){0};
        a->dirty = true;
        return;
    case SDL_EVENT_WINDOW_FOCUS_GAINED:
        terminal_focus(a,true);
        return;
    case SDL_EVENT_WINDOW_RESIZED:
        if (!(SDL_GetWindowFlags(a->window) & (SDL_WINDOW_MAXIMIZED | SDL_WINDOW_MINIMIZED | SDL_WINDOW_FULLSCREEN))) {
            a->normal_w = e->window.data1;
            a->normal_h = e->window.data2;
        }
        return;
    case SDL_EVENT_WINDOW_RESTORED:
    case SDL_EVENT_WINDOW_MAXIMIZED:
        a->maximized = e->type == SDL_EVENT_WINDOW_MAXIMIZED;
        SDL_FALLTHROUGH;
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
    case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
        sync_window_size(a);
        SDL_FALLTHROUGH;
    case SDL_EVENT_RENDER_TARGETS_RESET:
    case SDL_EVENT_RENDER_DEVICE_RESET:
    case SDL_EVENT_WINDOW_EXPOSED:
        a->term.grid.valid = false;
        a->dirty = true;
        return;
    case SDL_EVENT_WINDOW_MOUSE_LEAVE:
        a->term.hover = (Hover){0};
        a->mx = a->my = -1;
        if (a->header_hover >= 0 || a->settings.open) a->dirty = true;
        return;
    case SDL_EVENT_MOUSE_MOTION:
    case SDL_EVENT_MOUSE_BUTTON_UP:
    case SDL_EVENT_MOUSE_BUTTON_DOWN: {
        SDL_ConvertEventToRenderCoordinates(a->renderer,e);
        bool move = e->type == SDL_EVENT_MOUSE_MOTION;
        if (!move) a->shortcuts.tap = SDL_SCANCODE_UNKNOWN;
        int h = content_y(a,0);
        a->mx = (int)(move ? e->motion.x : e->button.x);
        a->my = (int)(move ? e->motion.y : e->button.y);
        int button = a->my < h ? header_action(a) : -1;
        if (button != a->header_hover || (a->my < h && a->settings.open && a->settings.hover != FIELD_COUNT))
            a->dirty = true;
        if (a->my < h && !a->term.selecting && !a->term.sent_button) {
            a->term.hover = (Hover){0};
            if (e->type == SDL_EVENT_MOUSE_BUTTON_DOWN && e->button.button == SDL_BUTTON_LEFT)
                header_click(a,button);
            return;
        }
        break;
    }
    case SDL_EVENT_TEXT_EDITING:
        a->shortcuts.tap = SDL_SCANCODE_UNKNOWN;
        a->shortcuts.text = 0;
        return;
    case SDL_EVENT_MOUSE_WHEEL:
        a->shortcuts.tap = SDL_SCANCODE_UNKNOWN;
        break;
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP:
    case SDL_EVENT_TEXT_INPUT:
        break;
    default: return;
    }
#ifdef __APPLE__
    if (e->type == SDL_EVENT_KEY_DOWN && (e->key.mod & SDL_KMOD_GUI) &&
        (e->key.key == SDLK_W || e->key.key == SDLK_Q)) {
        a->running = false;
        return;
    }
    if (e->type == SDL_EVENT_TEXT_INPUT && (SDL_GetModState() & SDL_KMOD_GUI)) return;
#endif
    if (!settings_event(a,e)) terminal_input(a,e);
}

int main(int argc, char **argv)
{
    const char *directory = argc == 3 && !strcmp(argv[1],"--working-directory") ? argv[2] : NULL;
    static App a;
    if (!init(&a,directory)) {
        fprintf(stderr,"Torden: %s\n",SDL_GetError());
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR,"Torden",SDL_GetError(),NULL);
        return 1;
    }
    SDL_AddEventWatch(live_resize,&a);
    bool bulk = false, compacting = false;
    while (a.running) {
        SDL_Event event;
        int timeout = a.dirty ? (bulk ? 2 : 8) : (compacting ? 4 : 250);
        timeout = terminal_hover_wait(&a.term,timeout);
        if (host_wait(&event,timeout)) {
            compacting = false;
            do { handle(&a,&event); } while (a.running && SDL_PollEvent(&event));
        } else if (!a.dirty && !a.term.hover.pending) compacting = terminal_idle(&a);
        if (!a.running) break;
        bulk = pty_drain(&a);
        update_pointer(&a);
        present(&a,bulk);
    }
    SDL_RemoveEventWatch(live_resize,&a);
    SDL_HideWindow(a.window);
    settings_save_window(&a);
    terminal_cancel_drag(&a);
    pty_close();
    shells_destroy(&a.shells);
    SDL_free(a.option_indices);
    terminal_free(&a);
    fonts_destroy(&a.fonts);
    SDL_DestroyTexture(a.wordmark);
    SDL_DestroyTexture(a.logo);
    SDL_DestroyCursor(a.ibeam);
    SDL_DestroyRenderer(a.renderer);
    SDL_DestroyWindow(a.window);
    SDL_Quit();
    return 0;
}

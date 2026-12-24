#include "torden.h"
#include <stdarg.h>
#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#else
#include <sys/stat.h>
#endif

static char error[1024];

bool app_error(const char *format, ...)
{
    va_list args;
    va_start(args,format);
    vsnprintf(error,sizeof(error),format,args);
    va_end(args);
    return false;
}

static fj_hit hit_test(fj_window *window, int x, int y, void *user)
{
    App *a = user;
    if (a->notice) return FJ_CLIENT;
    fj_size size = fj_get_size(window);
    int edge = px(a,4);
    bool left = x < edge, right = x >= size.pixel_width-edge;
    if (y < edge) return left ? FJ_TOP_LEFT : right ? FJ_TOP_RIGHT : FJ_TOP;
    if (y >= size.pixel_height-edge) return left ? FJ_BOTTOM_LEFT : right ? FJ_BOTTOM_RIGHT : FJ_BOTTOM;
    if (left) return FJ_LEFT;
    if (right) return FJ_RIGHT;
    if (y < content_y(a,0) && x < size.pixel_width - HEADER_BUTTONS*px(a,HEADER_BUTTON_WIDTH))
        return FJ_DRAG;
    return FJ_CLIENT;
}

static void update_pointer(App *a)
{
    bool text = a->my >= content_y(a,0) && !a->settings.open && !a->notice;
    if (text) {
        bool tracking = false;
        ghostty_terminal_get(a->term.vt,GHOSTTY_TERMINAL_DATA_MOUSE_TRACKING,&tracking);
        text = !tracking || (a->term.mods & FJ_SHIFT);
        if (text) a->term.hover = (Hover){0};
    }
    fj_set_cursor(a->window,text ? FJ_IBEAM : FJ_ARROW);
}

static void sync_size(App *a)
{
    fj_size size = fj_get_size(a->window);
    if (fj_get_state(a->window) == FJ_NORMAL) {
        a->normal_w = size.width;
        a->normal_h = size.height;
    }
    float scale = MAX(1.f,size.scale);
    if (a->width == size.pixel_width && a->height == size.pixel_height && a->scale == scale) return;
    a->width = size.pixel_width;
    a->height = size.pixel_height;
    if (scale != a->scale) {
        a->scale = scale;
        if (font_select(a,a->fonts.current,a->fonts.size)) return;
    }
    terminal_resize(a);
}

static void present(App *a, bool bulk)
{
    if (!a->dirty || !a->running) return;
    uint64_t now = ticks();
#ifdef __linux__
    // Avoid submitting a partial screen while the PTY is still filling it.
    // Keep processing events; a quiet poll or input ends the batch early.
    if (bulk && !a->term.clear_until_ns && now >= a->term.input_until && !a->term.sync_start) {
        if (!a->term.bulk_until) a->term.bulk_until = now + 12;
        if (now < a->term.bulk_until && !terminal_mode(a,GHOSTTY_MODE_SYNCHRONIZED_OUTPUT)) return;
    }
    a->term.bulk_until = 0;
#endif
    // During continuous output, give the next few milliseconds of input
    // feedback a shorter frame interval. A synchronized update still wins.
    uint64_t interval = now < a->term.input_until ? 2 : 8;
    if (bulk && !a->term.clear_until_ns && now - a->term.last_present < interval) return;
    bool synchronized = terminal_mode(a,GHOSTTY_MODE_SYNCHRONIZED_OUTPUT);
    if (synchronized) {
        if (!a->term.sync_start) a->term.sync_start = now;
        if (now - a->term.sync_start < 150) return;
    }
    draw_frame(a);
    if (!synchronized) a->term.sync_start = 0;
    if (!a->term.clear_until_ns) a->term.last_present = ticks();
}

static void live_resize(fj_window *window, void *user)
{
    (void)window;
    App *a = user;
    if (!a->running) return;
    // Output queued during the native drag was written for the previous size.
    pty_drain(a,false);
    if (!a->running) return;
    sync_size(a);
    present(a,false);
}

static bool init(App *a, const char *directory)
{
    const char *driver = getenv("FJORD_BACKEND");
    fj_backend backend = FJ_AUTO;
    if (driver && *driver) {
        if (!strcmp(driver,"x11")) backend = FJ_X11;
        else if (!strcmp(driver,"wayland")) backend = FJ_WAYLAND;
        else if (!strcmp(driver,"memory")) backend = FJ_MEMORY;
        else if (strcmp(driver,"auto")) return app_error("Unknown FJORD_BACKEND: %s",driver);
    }
    a->events = fj_open(backend,"dev.torden.terminal");
    if (!a->events) return app_error("%s",fj_error());
    if (directory) {
#ifdef _WIN32
        wchar_t path[32768];
        DWORD attr = MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,directory,-1,path,COUNT(path)) ?
                     GetFileAttributesW(path) : INVALID_FILE_ATTRIBUTES;
        if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY))
#else
        struct stat st;
        if (stat(directory,&st) || !S_ISDIR(st.st_mode))
#endif
            return app_error("Cannot open folder: %s",directory);
    }
    system_shells(&a->shells);
    if (!a->shells.count) return app_error("No usable shell was found.");
    if (!fonts_init(a)) return false;
    settings_load(a);
    a->scale = 1;
    a->header_hover = -1;
    a->window = fj_create(a->events,&(fj_window_desc){
        .title = "Torden", .width = a->normal_w, .height = a->normal_h,
        .min_width = 400, .min_height = 260,
        .flags = FJ_BORDERLESS | FJ_HIDDEN | (a->maximized ? FJ_START_MAXIMIZED : 0),
        .hit_test = hit_test, .live_resize = live_resize, .user = a
    });
    if (!a->window) return app_error("%s",fj_error());
    a->logo = read_icon();
    if (!a->logo) return app_error("Torden.png could not be loaded.");
    if (fj_driver(a->events) != FJ_WAYLAND && fj_driver(a->events) != FJ_MEMORY)
        fj_set_icon(a->window,a->logo);
    fj_size size = fj_get_size(a->window);
    a->width = size.pixel_width;
    a->height = size.pixel_height;
    a->scale = MAX(1.f,size.scale);
    if (!font_select(a,a->fonts.current,a->fonts.size) && !font_select(a,0,12))
        return app_error("Cannot load JetBrains Mono.");
    if (!terminal_init(a)) return false;
    a->shells.active = shell_index(&a->shells);
    if (!pty_open(a->events,a->term.size,&a->shells.items[a->shells.active],directory)) return false;
    a->running = a->dirty = true;
    fj_show(a->window,true);
    return true;
}

static void handle(App *a, const fj_event *e)
{
    switch (e->type) {
    case FJ_CLOSE:
        a->running = false;
        return;
    case FJ_WAKE:
#ifndef _WIN32
        collect_shells(&a->shells);
        if (a->settings.open) a->dirty = true;
#endif
        return;
    case FJ_CAPTURE_LOST:
        terminal_cancel_drag(a);
        return;
    case FJ_FOCUS_OUT:
        terminal_cancel_drag(a);
        terminal_focus(a,false);
        a->term.mods = 0;
        a->shortcuts = (ShortcutState){0};
        a->settings = (Settings){0};
        a->paste_requested = false;
        dismiss_notice(a);
        return;
    case FJ_FOCUS_IN:
        terminal_focus(a,true);
        return;
    case FJ_STATE:
        if (e->state != FJ_MINIMIZED) a->maximized = e->state == FJ_MAXIMIZED;
        a->term.grid.valid = false;
        a->dirty = true;
        return;
    case FJ_RESIZE:
        sync_size(a);
        a->term.grid.valid = false;
        a->dirty = true;
        return;
    case FJ_EXPOSE:
        a->term.grid.valid = false;
        a->dirty = true;
        return;
    case FJ_MOUSE_LEAVE:
        a->term.hover = (Hover){0};
        a->mx = a->my = -1;
        if (a->header_hover >= 0 || a->settings.open) a->dirty = true;
        return;
    case FJ_EDIT:
        a->shortcuts.tap = FJ_SCAN_UNKNOWN;
        a->shortcuts.text = 0;
        return;
    case FJ_CLIPBOARD:
        if (!a->settings.open && !a->notice) terminal_input(a,e);
        a->paste_requested = false;
        return;
    default: break;
    }
    if (a->notice) { handle_notice(a,e); return; }
    a->term.mods = e->mods;
    if (e->type >= FJ_MOUSE_MOVE && e->type <= FJ_WHEEL) {
        if (e->type != FJ_MOUSE_MOVE) a->shortcuts.tap = FJ_SCAN_UNKNOWN;
        a->mx = e->mouse.x;
        a->my = e->mouse.y;
        int button = header_action(a);
        if (button != a->header_hover) a->dirty = true;
        if (a->my < content_y(a,0) && !a->term.selecting && !a->term.sent_button) {
            a->term.hover = (Hover){0};
            if (e->type == FJ_MOUSE_DOWN && e->mouse.button == FJ_BUTTON_LEFT) header_click(a,button);
            return;
        }
    }
#ifdef __APPLE__
    if (e->type == FJ_KEY_DOWN && (e->key.mods & FJ_SUPER) && (e->key.key == 'w' || e->key.key == 'q')) {
        a->running = false;
        return;
    }
#endif
    if (!settings_event(a,e)) terminal_input(a,e);
}

static int run(const char *directory)
{
    static App a;
    if (init(&a,directory)) {
        bool bulk = false, compacting = false;
        while (a.running) {
            fj_event e;
            // Wake promptly for the end of a burst or a pending clear.
            // Input and new PTY data can interrupt either wait.
            bool urgent = bulk || (a.term.clear_until_ns && !a.term.sync_start);
            int timeout = a.dirty ? (urgent ? 1 : 8) : (compacting ? 4 : 250);
            int rc = fj_wait(a.events,&e,terminal_hover_wait(&a.term,timeout));
            if (rc > 0) {
                compacting = false;
                for (int n=0; n<128; ++n) {
                    handle(&a,&e);
                    if (!a.running || n==127 || (rc=fj_poll(a.events,&e)) <= 0) break;
                }
            } else if (!rc && !a.dirty && !a.term.hover.pending) compacting = terminal_idle(&a);
            if (rc < 0) { app_error("%s",fj_error()); break; }
            if (!a.running) break;
            bulk = pty_drain(&a,bulk && a.dirty);
            update_pointer(&a);
            present(&a,bulk);
        }
        a.running = false;
        fj_show(a.window,false);
        settings_save_window(&a);
        terminal_cancel_drag(&a);
        pty_close();
        terminal_free(&a);
    } else if (!error[0]) app_error("Initialization failed.");
    shells_destroy(&a.shells);
    free(a.option_indices);
    free(a.pending_paste);
    fonts_destroy(&a.fonts);
    fj_surface_free(a.wordmark);
    fj_surface_free(a.logo);
    fj_close(a.events);
    if (!*error) return 0;
    fprintf(stderr,"Torden: %s\n",error);
#ifdef _WIN32
    wchar_t msg[1024];
    if (MultiByteToWideChar(CP_UTF8,0,error,-1,msg,COUNT(msg)))
        MessageBoxW(NULL,msg,L"Torden",MB_ICONERROR);
#endif
    return 1;
}

#ifdef _WIN32
int WINAPI wWinMain(HINSTANCE instance, HINSTANCE prev, PWSTR command, int show)
{
    (void)instance; (void)prev; (void)command; (void)show;
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    int argc = 0;
    LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(),&argc);
    char *directory = NULL;
    if (argv && argc == 3 && !wcscmp(argv[1],L"--working-directory")) {
        int n = WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,argv[2],-1,NULL,0,NULL,NULL);
        if (!n || !(directory = malloc(n))) { LocalFree(argv); return 1; }
        WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,argv[2],-1,directory,n,NULL,NULL);
    }
    LocalFree(argv);
    int result = run(directory);
    free(directory);
    return result;
}
#else
int main(int argc, char **argv)
{
    return run(argc == 3 && !strcmp(argv[1],"--working-directory") ? argv[2] : NULL);
}
#endif

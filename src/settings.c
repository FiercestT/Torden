#include "torden.h"
#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#define SETTING_SIZE (FONT_NAME + 32)
#ifdef __APPLE__
#define APP_MOD GHOSTTY_MODS_SUPER
#else
#define APP_MOD GHOSTTY_MODS_CTRL
#endif

static const char *labels[] = {"Shell", "Theme", "Font", "Size", "Caret", "Ligatures", "Title"};
static const char *ligature_options[] = {"Enabled", "Disabled"};
static const char *title_options[] = {"Torden + title", "Title only", "Torden only", "None"};
static const Caret carets[] = {
    {"Block", GHOSTTY_CURSOR_STYLE_BLOCK},
    {"Bar", GHOSTTY_CURSOR_STYLE_BAR},
    {"Underline", GHOSTTY_CURSOR_STYLE_UNDERLINE},
    {"Hollow block", GHOSTTY_CURSOR_STYLE_BLOCK_HOLLOW},
};

// Open once, validate the open file, and read into a small caller-owned buffer.
static bool read_setting(const App *a, const char *key, char data[SETTING_SIZE])
{
    char file[1100];
    SDL_snprintf(file,sizeof(file),"%s/%s",a->config,key);
#ifdef _WIN32
    wchar_t path[1100];
    if (!MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,file,-1,path,COUNT(path))) return false;
    HANDLE in = CreateFileW(path,GENERIC_READ,FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            NULL,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,NULL);
    if (in == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size;
    DWORD n = 0;
    bool ok = GetFileType(in) == FILE_TYPE_DISK && GetFileSizeEx(in,&size) &&
              size.QuadPart > 0 && size.QuadPart < SETTING_SIZE &&
              ReadFile(in,data,SETTING_SIZE,&n,NULL) && n == size.QuadPart;
    CloseHandle(in);
#else
    int fd = open(file,O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return false;
    struct stat st;
    ssize_t n = 0;
    bool ok = !fstat(fd,&st) && S_ISREG(st.st_mode) && st.st_size > 0 &&
              st.st_size < SETTING_SIZE && (n = read(fd,data,SETTING_SIZE)) == st.st_size;
    close(fd);
#endif
    if (!ok || memchr(data,0,n)) return false;
    data[n] = 0;
    if (strcmp(key,"font")) data[strcspn(data,"\r\n")] = 0;
    return true;
}

static char *trim(char *s)
{
    s += strspn(s," \t");
    size_t n = strlen(s);
    while (n && (s[n-1] == ' ' || s[n-1] == '\t')) s[--n] = 0;
    return s;
}

// File-only shortcuts: optional Ctrl+Shift+Alt+Super prefixes and one SDL
// key name. Commit only a complete binding so typos keep the default.
static void parse_keybind(Keybind *bind, char *value)
{
    GhosttyMods mods = 0;
    char *name = trim(value), *plus;
    while ((plus = strchr(name,'+')) && plus[1]) {
        *plus = 0;
        name = trim(name);
        GhosttyMods mod;
        if (!SDL_strcasecmp(name,"Ctrl")) mod = GHOSTTY_MODS_CTRL;
        else if (!SDL_strcasecmp(name,"Shift")) mod = GHOSTTY_MODS_SHIFT;
        else if (!SDL_strcasecmp(name,"Alt")) mod = GHOSTTY_MODS_ALT;
        else if (!SDL_strcasecmp(name,"Super") || !SDL_strcasecmp(name,"Cmd")) mod = GHOSTTY_MODS_SUPER;
        else return;
        if (mods & mod) return;
        mods |= mod;
        name = trim(plus+1);
    }
    SDL_Keycode key;
    if (!SDL_strcasecmp(name,"RAlt") || !SDL_strcasecmp(name,"Right Alt")) key = SDLK_RALT;
    else if (!SDL_strcasecmp(name,"Plus") || !strcmp(name,"+")) key = SDLK_PLUS;
    else if (!SDL_strcasecmp(name,"Minus")) key = SDLK_MINUS;
    else key = SDL_GetKeyFromName(name);
    if (!key || !SDL_GetScancodeFromKey(key,NULL) || key == SDLK_MODE || key == SDLK_LEVEL5_SHIFT ||
        (mods && key >= SDLK_LCTRL && key <= SDLK_RGUI)) return;
    *bind = (Keybind){key,mods};
}

void settings_load(App *a)
{
    int length = 0;
#ifdef _WIN32
    const char *dir = SDL_getenv("APPDATA");
    if (dir && *dir) length = SDL_snprintf(a->config, sizeof(a->config), "%s/Torden", dir);
#elif defined(__APPLE__)
    char *dir = SDL_GetPrefPath("","Torden");
    if (dir) {
        length = (int)SDL_strlcpy(a->config,dir,sizeof(a->config));
        if (length > 0 && length < COUNT(a->config) && a->config[length-1] == '/')
            a->config[length-1] = 0;
        SDL_free(dir);
    }
#else
    const char *dir = SDL_getenv("XDG_CONFIG_HOME");
    if (dir && *dir == '/') length = SDL_snprintf(a->config, sizeof(a->config), "%s/Torden", dir);
    else if ((dir = SDL_getenv("HOME")) && *dir == '/')
        length = SDL_snprintf(a->config, sizeof(a->config), "%s/.config/Torden", dir);
#endif
    a->theme = themes;
    a->shells.selected = SHELL_AUTO;
    a->normal_w = 1000;
    a->normal_h = 632;
    a->zoom_in = (Keybind){SDLK_PLUS,APP_MOD};
    a->zoom_out = (Keybind){SDLK_MINUS,APP_MOD};
    a->toggle_titlebar = (Keybind){SDLK_RALT,0};
    if (length <= 0 || length >= COUNT(a->config)) {
        a->config[0] = 0;
        return;
    }
    char value[SETTING_SIZE];
    if (read_setting(a,"key-zoom-in",value)) parse_keybind(&a->zoom_in,value);
    if (read_setting(a,"key-zoom-out",value)) parse_keybind(&a->zoom_out,value);
    if (read_setting(a,"key-titlebar",value)) parse_keybind(&a->toggle_titlebar,value);
    a->hide_titlebar = read_setting(a,"titlebar",value) && !SDL_strcasecmp(value,"off");
    if (read_setting(a,"window",value)) {
        int w, h, maximized;
        char extra;
        if (sscanf(value,"%5dx%5d %1d%c",&w,&h,&maximized,&extra) == 3 &&
            w >= 400 && h >= 260 && (maximized == 0 || maximized == 1)) {
            a->normal_w = w;
            a->normal_h = h;
            a->maximized = maximized != 0;
        }
    }
    // Resolve a saved choice only against executables found on this machine.
    // Missing or uninstalled shells fall back to Auto.
    if (read_setting(a,"shell",value) && strcmp(value,"Auto")) {
#ifndef _WIN32
        path_shells(&a->shells,value);
#endif
        for (int i=0; i<a->shells.count; ++i)
            if (!strcmp(value,a->shells.items[i].name)) a->shells.selected = i;
    }
    if (read_setting(a,"theme",value)) {
        for (int i = 0; i < theme_count; ++i)
            if (!strcmp(value,themes[i].name)) a->theme = &themes[i];
    }
    if (read_setting(a,"font",value)) {
        char *nl = strchr(value,'\n');
        if (nl) {
            long size = strtol(nl + 1, NULL, 10);
            if (size >= MIN_FONT_SIZE && size <= MAX_FONT_SIZE) a->fonts.size = (int)size;
        }
        value[strcspn(value,"\r\n")] = 0;
        if (*value && SDL_strcasecmp(value,a->fonts.items[0].name)) {
            fonts_list(&a->fonts);
            for (int i=1; i<a->fonts.count; ++i)
                if (!SDL_strcasecmp(value,a->fonts.items[i].name)) a->fonts.current = i;
        }
    }
    if (read_setting(a,"caret",value)) {
        for (int i=0; i<COUNT(carets); ++i)
            if (!strcmp(value,carets[i].name)) a->caret = &carets[i];
    }
    if (read_setting(a,"ligatures",value)) a->fonts.ligatures = SDL_strcasecmp(value,"off") != 0;
    if (read_setting(a,"title",value)) {
        for (int i=0; i<COUNT(title_options); ++i)
            if (!strcmp(value,title_options[i])) a->title_mode = (TitleMode)i;
    }
}

// One window changing its appearance must not overwrite a shell selected
// in another, already-open window.
static void write_setting(const App *a, const char *key, const char *value)
{
    if (!a->config[0] || !SDL_CreateDirectory(a->config)) return;
    char file[1100];
    SDL_snprintf(file,sizeof(file),"%s/%s",a->config,key);
    // Replace a complete setting atomically. Never truncate through a link,
    // and don't leave a partial font or shell preference for another window.
    char pending[1152];
    SDL_snprintf(pending,sizeof(pending),"%s.%" SDL_PRIu64 ".tmp",file,SDL_GetTicksNS());
#ifdef _WIN32
    wchar_t *path = (wchar_t *)SDL_iconv_string("WCHAR_T","UTF-8",pending,strlen(pending)+1);
    FILE *out = path ? _wfopen(path,L"wbx") : NULL;
    SDL_free(path);
#else
    FILE *out = fopen(pending,"wbx");
#endif
    if (!out) return;
    bool ok = fputs(value,out) >= 0;
    if (fclose(out) || !ok || !SDL_RenamePath(pending,file)) SDL_RemovePath(pending);
}

void settings_save_window(const App *a)
{
    if (!a->config[0]) return;
    char value[32], saved[SETTING_SIZE];
    SDL_snprintf(value,sizeof(value),"%dx%d %d",a->normal_w,a->normal_h,a->maximized);
    // Another window may have closed since launch. Last window closed wins.
    if (read_setting(a,"window",saved) && !strcmp(value,saved)) return;
    SDL_strlcat(value,"\n",sizeof(value));
    write_setting(a,"window",value);
}

static bool change_font(App *a, int family, int size)
{
    if (!font_select(a,family,size)) return false;
    char spec[SETTING_SIZE];
    SDL_snprintf(spec,sizeof(spec),"%s\n%d\n",a->fonts.items[family].name,size);
    write_setting(a,"font",spec);
    return true;
}

static bool searchable(Field field)
{
    return field == FIELD_THEME || field == FIELD_FAMILY;
}

static const char *option_name(const App *a, Field field, int index)
{
    return field == FIELD_THEME ? themes[index].name : a->fonts.items[index].name;
}

// Accept "JetBrainsMono" and "rosepine" without losing non-Latin family names.
static void search_key(char key[FONT_NAME], const char *s, bool keep_spaces)
{
    char *out = key;
    while (*s && out < key+FONT_NAME-1) {
        if (!keep_spaces && *s == ' ') ++s;
        else if (!strncmp(s,"é",2) || !strncmp(s,"É",2)) {
            *out++ = 'e';
            s += 2;
        } else *out++ = *s++;
    }
    *out = 0;
}

static void filter_options(App *a)
{
    Settings *s = &a->settings;
    int *indices = a->option_indices;
    s->matches = s->field == FIELD_THEME ? theme_count : a->fonts.count;
    for (int i=0; i<s->matches; ++i) indices[i] = i;

    char words[FONT_NAME], *save = NULL;
    search_key(words,s->search,true);
    for (char *word=SDL_strtok_r(words," ",&save); word; word=SDL_strtok_r(NULL," ",&save)) {
        int kept = 0;
        bool light = !SDL_strcasecmp(word,"light"), dark = !SDL_strcasecmp(word,"dark");
        for (int i=0; i<s->matches; ++i) {
            int index = indices[i];
            if (s->field == FIELD_THEME && (light || dark)) {
                if (theme_is_light(&themes[index]) != light) continue;
            } else {
                char name[FONT_NAME];
                search_key(name,option_name(a,s->field,index),false);
                if (!SDL_strcasestr(name,word)) continue;
            }
            indices[kept++] = index;
        }
        s->matches = kept;
    }
}

static int options(const App *a)
{
    if (a->settings.field == FIELD_SHELL) return a->shells.count+1;
    if (searchable(a->settings.field)) return a->settings.matches;
    if (a->settings.field == FIELD_CARET) return COUNT(carets)+1;
    if (a->settings.field == FIELD_LIGATURES) return COUNT(ligature_options);
    if (a->settings.field == FIELD_TITLE) return COUNT(title_options);
    return MAX_FONT_SIZE - MIN_FONT_SIZE + 1;
}

static int option_index(const App *a, int row)
{
    return searchable(a->settings.field) ? a->option_indices[row] : row;
}

static int selected(const App *a, Field field)
{
    if (field == FIELD_SHELL) return a->shells.selected+1;
    if (field == FIELD_THEME) return (int)(a->theme - themes);
    if (field == FIELD_FAMILY) return a->fonts.current;
    if (field == FIELD_CARET) return a->caret ? (int)(a->caret-carets)+1 : 0;
    if (field == FIELD_LIGATURES) return a->fonts.ligatures ? 0 : 1;
    if (field == FIELD_TITLE) return a->title_mode;
    return a->fonts.size - MIN_FONT_SIZE;
}

// Recalculate on open and font changes, not while drawing or filtering.
void settings_measure(App *a)
{
    if (a->fonts.panel_width) return;
    int label = text_width(a,"Settings"), theme = 0;
    for (int i=0; i<COUNT(labels); ++i)
        label = SDL_max(label,text_width(a,labels[i]));
    for (int i=0; i<theme_count; ++i)
        theme = SDL_max(theme,text_width(a,themes[i].name));
    a->fonts.label_width = SDL_clamp(label+px(a,28),px(a,86),px(a,136));
    int width = a->fonts.label_width + px(a,78) + theme;
    a->fonts.panel_width = SDL_clamp(width,px(a,360),px(a,460));
}

static int row_height(const App *a)
{
    int room = a->height - content_y(a,7+51+10);
    return SDL_clamp(room/FIELD_COUNT,px(a,24),px(a,39));
}

static SDL_Rect panel(const App *a)
{
    int width = SDL_min(a->fonts.panel_width,a->width-px(a,24));
    return (SDL_Rect){a->width - width - px(a,12), content_y(a,7), width,
                      px(a, 51) + FIELD_COUNT*row_height(a)};
}

static SDL_Rect box(const App *a, Field field)
{
    SDL_Rect p = panel(a);
    int step = row_height(a), left = a->fonts.label_width;
    return (SDL_Rect){p.x+left,p.y+px(a,43)+step*field,p.w-left-px(a,16),
                      SDL_max(step-px(a,8),px(a,19))};
}

static SDL_Rect list(const App *a)
{
    SDL_Rect r = box(a, a->settings.field);
    int row = px(a, 28);
    int room = a->height - (r.y + r.h) - px(a, 12);
    int above = r.y - content_y(a,12);
    bool up = room < 4 * row && room < above;
    int count = SDL_clamp((up ? above : room) / row, 1, SDL_clamp(options(a),1,9));
    r.y = up ? r.y - count * row - px(a, 4) : r.y + r.h + px(a, 4);
    r.h = count * row;
    return r;
}

static bool over(const App *a, SDL_Rect r)
{
    SDL_Point mouse = {a->mx,a->my};
    return SDL_PointInRect(&mouse, &r);
}

static Field hovered_field(const App *a)
{
    for (Field i=0; i<FIELD_COUNT; ++i)
        if (over(a,box(a,i))) return i;
    return FIELD_COUNT;
}

static void rounded(App *a, SDL_Rect r, int radius, uint32_t c)
{
    fill(a, (SDL_Rect){r.x, r.y+radius, r.w, r.h-2*radius}, c);
    for (int i = 0; i < radius; ++i) {
        float dy = radius-i-.5f;
        int inset = radius - (int)SDL_roundf(SDL_sqrtf(radius*radius - dy*dy));
        line(a,r.x+inset,r.y+i,r.x+r.w-1-inset,r.y+i,c);
        line(a,r.x+inset,r.y+r.h-1-i,r.x+r.w-1-inset,r.y+r.h-1-i,c);
    }
}

static void frame(App *a, SDL_Rect r, int radius, uint32_t border, uint32_t bg)
{
    rounded(a,r,radius,border);
    rounded(a,(SDL_Rect){r.x+1,r.y+1,r.w-2,r.h-2},radius-1,bg);
}

static void option_text(App *a, SDL_Rect rect, Field field, int index, uint32_t ink)
{
    int x = rect.x + px(a, 11), y = rect.y + rect.h/2;
    const char *name;
    char label[FONT_NAME+16];
    if (field == FIELD_SHELL) {
        if (index) name = a->shells.items[index-1].name;
        else {
            SDL_snprintf(label,sizeof(label),"Auto (%s)",a->shells.items[a->shells.automatic].name);
            name = label;
        }
    } else if (searchable(field)) {
        name = option_name(a,field,index);
    } else if (field == FIELD_CARET) {
        name = index ? carets[index-1].name : "Auto";
        if (index) {
            SDL_Rect sample = {x,y-px(a,7),px(a,9),px(a,14)};
            draw_caret(a,carets[index-1].style,sample,ink);
            x += px(a,20);
        }
    } else if (field == FIELD_LIGATURES) {
        name = ligature_options[index];
    } else if (field == FIELD_TITLE) {
        name = title_options[index];
    } else {
        SDL_snprintf(label,sizeof(label),"%d pt",index+MIN_FONT_SIZE);
        name = label;
    }
    if (field == FIELD_THEME) {
        const int colors[] = {4,6,5,1};
        int r = px(a, 6), pad = px(a,3);
        rounded(a,(SDL_Rect){x-pad,y-r-pad,2*(r+pad),2*(r+pad)},pad,themes[index].bg);
        for (int k = 0; k < 4; ++k)
            fill(a,(SDL_Rect){x+(k%2)*r,y-r+(k/2)*r,r,r},themes[index].ansi[colors[k]]);
        x += px(a, 23);
    }
    rect.w -= px(a, 25);
    clipped_text(a,name,x,rect,ink,false);
}

static void draw_search(App *a, SDL_Rect r)
{
    char hint[48];
    bool themes_list = a->settings.field == FIELD_THEME;
    SDL_snprintf(hint,sizeof(hint),"Type to filter %d %s",themes_list ? theme_count : a->fonts.count,
                 themes_list ? "themes" : "fonts");
    const char *query = a->settings.search;
    uint32_t fg = a->theme->fg, muted = blend(a->theme->bg,fg,70);
    r.x += px(a,11);
    r.w -= px(a,36);
    int w = text_width(a,query);
    int x = r.x + SDL_min(0,r.w-w-px(a,4));
    SDL_SetRenderClipRect(a->renderer,&r);
    ui_text(a,*query ? query : hint,x,r.y+r.h/2,*query ? fg : muted);
    if (*query) line(a,x+w+1,r.y+px(a,5),x+w+1,r.y+r.h-px(a,5),fg);
    SDL_SetRenderClipRect(a->renderer,NULL);
}

void draw_settings(App *a)
{
    Settings *s = &a->settings;
    SDL_Rect p = panel(a);
    uint32_t fg = a->theme->fg, bg = a->theme->bg;
    uint32_t edge = blend(bg,fg,18), surface = blend(bg,fg,7);
    uint32_t accent = a->theme->ansi[4];
    GhosttyColorRgb border = rgb(accent), panel_bg = rgb(surface);
    if (ghostty_color_contrast(&border,&panel_bg) < 2.5) accent = fg;
    frame(a,p,px(a,10),edge,surface);
    ui_text(a,"Settings",p.x+px(a,16),p.y+px(a,21),fg);
    if (shell_index(&a->shells) != a->shells.active) {
        const char *notice = "New shell on next launch";
        if (text_width(a,notice) > p.w-a->fonts.label_width-px(a,40)) notice = "On next launch";
        ui_text(a,notice,p.x+a->fonts.label_width,p.y+px(a,21),blend(bg,fg,73));
    }
    int x = p.x+p.w-px(a,22), y = p.y+px(a,21), d = px(a,4);
    line(a,x-d,y-d,x+d,y+d,fg);
    line(a,x+d,y-d,x-d,y+d,fg);
    s->hover = hovered_field(a);
    for (Field i = 0; i < FIELD_COUNT; ++i) {
        SDL_Rect r = box(a,i);
        y = r.y+r.h/2;
        ui_text(a,labels[i],p.x+px(a,16),y,fg);
        bool focus = s->field == i;
        frame(a,r,px(a,5),focus ? accent : edge,blend(bg,fg,s->hover == i ? 10 : 3));
        if (searchable(i) && focus && s->expanded) draw_search(a,r);
        else option_text(a,r,i,selected(a,i),fg);
        x = r.x+r.w-px(a,16);
        line(a,x-d,y-d/2,x,y+d/2,fg);
        line(a,x,y+d/2,x+d,y-d/2,fg);
    }
    if (!s->expanded) return;
    SDL_Rect r = list(a);
    int step = px(a,28), count = r.h/step, total = options(a);
    frame(a,(SDL_Rect){r.x-1,r.y-1,r.w+2,r.h+2},px(a,5),edge,surface);
    if (!total) {
        const char *empty = s->field == FIELD_THEME ? "No matching themes" : "No matching fonts";
        ui_text(a,empty,r.x+px(a,11),r.y+step/2,blend(bg,fg,73));
        return;
    }
    s->first = SDL_min(s->first,total-count);
    int current = selected(a,s->field);
    for (int i = 0; i < count; ++i) {
        SDL_Rect item = {r.x,r.y+i*step,r.w,step};
        int k = i+s->first;
        int index = option_index(a,k);
        uint32_t ink = fg;
        if (k == s->highlight) {
            rounded(a,item,px(a,4),a->theme->selection);
            ink = a->theme->selection_text;
        }
        option_text(a,item,s->field,index,ink);
        if (index == current) {
            x = item.x + item.w - px(a,18);
            y = item.y + step/2;
            line(a,x-d,y,x-1,y+d-1,ink);
            line(a,x-1,y+d-1,x+d+1,y-d,ink);
        }
    }
    if (count < total) {
        int h = SDL_max(px(a,13), r.h * count / total);
        y = r.y + (r.h-h) * s->first / (total-count);
        fill(a,(SDL_Rect){r.x+r.w-px(a,3),y,px(a,2),h},blend(bg,fg,45));
    }
}

void toggle_settings(App *a)
{
    terminal_cancel_drag(a);
    a->settings = (Settings){ .open = !a->settings.open };
    if (a->settings.open) {
#ifndef _WIN32
        scan_shells(&a->shells);
#endif
        settings_measure(a);
    }
    terminal_focus(a,!a->settings.open);
    a->dirty = true;
}

static void highlight(App *a, int value)
{
    Settings *s = &a->settings;
    int total = options(a);
    if (!total) {
        s->first = s->highlight = 0;
        return;
    }
    int rows = list(a).h / px(a,28);
    s->highlight = SDL_clamp(value,0,total-1);
    s->first = SDL_clamp(s->first,s->highlight-rows+1,s->highlight);
    s->first = SDL_clamp(s->first,0,total-rows);
}

static void activate(App *a, Field field)
{
    Settings *s = &a->settings;
    if (searchable(field)) {
        if (field == FIELD_FAMILY) fonts_list(&a->fonts);
        int count = field == FIELD_THEME ? theme_count : a->fonts.count;
        int *indices = SDL_realloc(a->option_indices,count*sizeof(*indices));
        if (!indices) return;
        a->option_indices = indices;
    }
    s->field = field;
    s->expanded = true;
    s->search[0] = 0;
    if (searchable(field)) filter_options(a);
    int current = selected(a,field);
    s->first = current-3;
    highlight(a,current);
}

static void choose(App *a)
{
    Settings *s = &a->settings;
    if (!options(a)) return;
    int i = option_index(a,s->highlight);
    if (i == selected(a,s->field)) {
        s->expanded = false;
        return;
    }
    if (s->field == FIELD_SHELL) {
        a->shells.selected = i-1;
        write_setting(a,"shell",i ? a->shells.items[i-1].name : "Auto");
    } else if (s->field == FIELD_THEME) {
        a->theme = &themes[i];
        terminal_theme(a);
        write_setting(a,"theme",a->theme->name);
    } else if (s->field == FIELD_FAMILY) {
        if (!change_font(a,i,a->fonts.size)) return;
    } else if (s->field == FIELD_CARET) {
        a->caret = i ? &carets[i-1] : NULL;
        write_setting(a,"caret",a->caret ? a->caret->name : "Auto");
    } else if (s->field == FIELD_TITLE) {
        a->title_mode = (TitleMode)i;
        a->term.title_pending = true;
        write_setting(a,"title",title_options[i]);
    } else if (s->field == FIELD_LIGATURES) {
        Fonts *fonts = &a->fonts;
        bool previous = fonts->ligatures;
        fonts->ligatures = i == 0;
        if (!font_select(a,fonts->current,fonts->size)) {
            fonts->ligatures = previous;
            return;
        }
        write_setting(a,"ligatures",fonts->ligatures ? "on" : "off");
    } else if (!change_font(a,a->fonts.current,i+MIN_FONT_SIZE)) return;
    s->expanded = false;
}

static void edit_search(App *a, const char *input)
{
    Settings *s = &a->settings;
    if (input) {
        if (!s->search[0] && !strcmp(input," ")) return;
        size_t len = strlen(s->search);
        SDL_utf8strlcpy(s->search+len,input,sizeof(s->search)-len);
    } else if (s->search[0]) {
        const char *end = s->search+strlen(s->search);
        SDL_StepBackUTF8(s->search,&end);
        s->search[end-s->search] = 0;
    }
    filter_options(a);
    // "One Dark" should select that exact name before "Atom One Dark".
    int row = s->search[0] ? 0 : selected(a,s->field);
    for (int i=0; i<s->matches; ++i)
        if (!SDL_strcasecmp(s->search,option_name(a,s->field,a->option_indices[i]))) row = i;
    highlight(a,row);
}

static SDL_Keycode zoom_symbol(SDL_Keycode key)
{
    if (key == SDLK_EQUALS || key == SDLK_KP_PLUS) return SDLK_PLUS;
    if (key == SDLK_KP_MINUS) return SDLK_MINUS;
    return key;
}

static bool matches(Keybind bind, SDL_Keycode key, GhosttyMods mods)
{
    // Keep Ctrl+=, shifted +/- and the keypad equivalents.
    if (bind.key == SDLK_PLUS || bind.key == SDLK_MINUS) {
        key = zoom_symbol(key);
        if (!(bind.mods & GHOSTTY_MODS_SHIFT)) mods &= ~GHOSTTY_MODS_SHIFT;
    }
    return key == bind.key && mods == bind.mods;
}

enum { UNBOUND, ZOOM_IN, ZOOM_OUT, TOGGLE_TITLEBAR, TOGGLE_SETTINGS };

static Uint8 shortcut_action(const App *a, const SDL_KeyboardEvent *k, bool modifier)
{
    SDL_Keycode key = k->key;
    GhosttyMods mods = modifiers(k->mod);
    if (modifier) {
        // Accept AltGr (Mode) on Right Alt, but leave Compose and other
        // layout-specific replacements alone.
        if (k->scancode == SDL_SCANCODE_RALT && key == SDLK_MODE) key = SDLK_RALT;
        if (key != SDL_SCANCODE_TO_KEYCODE(k->scancode)) return UNBOUND;
        static const SDL_Keymod own[] = {
            SDL_KMOD_LCTRL, SDL_KMOD_LSHIFT, SDL_KMOD_LALT, SDL_KMOD_LGUI,
            SDL_KMOD_RCTRL, SDL_KMOD_RSHIFT, SDL_KMOD_RALT | SDL_KMOD_MODE, SDL_KMOD_RGUI
        };
        SDL_Keymod allowed = own[k->scancode-SDL_SCANCODE_LCTRL] | SDL_KMOD_CAPS | SDL_KMOD_NUM | SDL_KMOD_SCROLL;
        if (a->shortcuts.held || (k->mod & ~allowed)) return UNBOUND;
        mods = 0;
    } else if (k->mod & (SDL_KMOD_RALT | SDL_KMOD_MODE | SDL_KMOD_LEVEL5)) return UNBOUND;
    if (key == SDLK_COMMA && (mods & ~GHOSTTY_MODS_SHIFT) == APP_MOD) return TOGGLE_SETTINGS;
    if (matches(a->toggle_titlebar,key,mods)) return TOGGLE_TITLEBAR;
    if (matches(a->zoom_in,key,mods)) return ZOOM_IN;
    if (matches(a->zoom_out,key,mods)) return ZOOM_OUT;
    return UNBOUND;
}

static bool shortcut_event(App *a, const SDL_Event *e)
{
    ShortcutState *s = &a->shortcuts;
    if (e->type == SDL_EVENT_TEXT_INPUT) {
        s->tap = SDL_SCANCODE_UNKNOWN;
        SDL_Keycode expected = s->text;
        s->text = 0;
        const char *text = e->text.text;
        return expected && zoom_symbol(SDL_StepUTF8(&text,NULL)) == expected && !*text;
    }
    if (e->type != SDL_EVENT_KEY_DOWN && e->type != SDL_EVENT_KEY_UP) return false;
    const SDL_KeyboardEvent *k = &e->key;
    SDL_Scancode code = k->scancode;
    s->text = 0;
    if (s->tap != code) s->tap = SDL_SCANCODE_UNKNOWN;
    if (!code || (unsigned)code >= SDL_SCANCODE_COUNT) return false;

    // Remember which presses we consumed, even when modifiers are released
    // first. A Kitty application must not see an orphaned repeat or release.
    Uint8 action = s->action[code];
    if (k->down) {
        bool modifier = code >= SDL_SCANCODE_LCTRL && code <= SDL_SCANCODE_RGUI;
        if (!k->repeat) {
            s->action[code] = action = shortcut_action(a,k,modifier);
            ++s->held;
            if (modifier && action) s->tap = code;
        }
        if (!action || modifier) return action != UNBOUND;
        s->text = zoom_symbol(SDL_GetKeyFromScancode(code,k->mod,false));
        if (k->repeat && (action == TOGGLE_TITLEBAR || action == TOGGLE_SETTINGS ||
                          action != shortcut_action(a,k,false))) return true;
    } else {
        if (s->held) --s->held;
        s->action[code] = UNBOUND;
        if (!s->tap) return action != UNBOUND;
        s->tap = SDL_SCANCODE_UNKNOWN;
        // SDL synthesizes releases just before queuing focus loss.
        if (SDL_HasEvent(SDL_EVENT_WINDOW_FOCUS_LOST)) return true;
    }
    if (action == TOGGLE_SETTINGS) {
        toggle_settings(a);
        return true;
    }
    if (action == TOGGLE_TITLEBAR) {
        terminal_cancel_drag(a);
        a->hide_titlebar = !a->hide_titlebar;
        terminal_resize(a);
        if (a->settings.expanded) highlight(a,a->settings.highlight);
        write_setting(a,"titlebar",a->hide_titlebar ? "off" : "on");
        return true;
    }
    int delta = action == ZOOM_IN ? 1 : -1;
    int size = SDL_clamp(a->fonts.size+delta,MIN_FONT_SIZE,MAX_FONT_SIZE);
    if (size != a->fonts.size && change_font(a,a->fonts.current,size) &&
        a->settings.expanded && a->settings.field == FIELD_SIZE)
        highlight(a,selected(a,FIELD_SIZE));
    return true;
}

bool settings_event(App *a, const SDL_Event *e)
{
    Settings *s = &a->settings;
    if (shortcut_event(a,e)) return true;
    if (!s->open) return false;
    if (e->type == SDL_EVENT_KEY_UP || e->type == SDL_EVENT_MOUSE_BUTTON_UP) return true;
    SDL_Rect r = s->expanded ? list(a) : (SDL_Rect){0};
    int step = px(a,28), rows = r.h / step;
    int total = s->expanded ? options(a) : 0;
    if (total) s->first = SDL_min(s->first,total-rows);
    if (e->type == SDL_EVENT_MOUSE_MOTION) {
        int row = total && over(a,r) ? s->first+(a->my-r.y)/step : s->highlight;
        if (row != s->highlight || hovered_field(a) != s->hover) a->dirty = true;
        s->highlight = row;
        return true;
    }
    a->dirty = true;
    if (e->type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
        SDL_Rect p = panel(a);
        if (s->expanded && over(a,r)) {
            if (!total) return true;
            s->highlight = s->first+(a->my-r.y)/step;
            choose(a);
        } else if (!over(a,p) || (a->mx > p.x+p.w-px(a,42) && a->my < p.y+px(a,40))) {
            toggle_settings(a);
        } else {
            Field field = hovered_field(a);
            if (field == FIELD_COUNT || (s->expanded && s->field == field)) s->expanded = false;
            else activate(a,field);
        }
    } else if (total && e->type == SDL_EVENT_MOUSE_WHEEL) {
        int dy = (int)SDL_roundf(e->wheel.y*3);
        s->first = SDL_clamp(s->first-dy,0,total-rows);
        s->highlight = s->first + SDL_clamp((a->my-r.y)/step,0,rows-1);
    } else if (e->type == SDL_EVENT_KEY_DOWN) {
        SDL_Keycode key = e->key.key;
        if (key == SDLK_ESCAPE) {
            if (s->expanded) s->expanded = false;
            else toggle_settings(a);
        } else if (key == SDLK_TAB || (!s->expanded && (key == SDLK_UP || key == SDLK_DOWN))) {
            bool back = key == SDLK_UP || (e->key.mod & SDL_KMOD_SHIFT);
            s->field = (s->field + (back ? FIELD_COUNT-1 : 1)) % FIELD_COUNT;
            s->expanded = false;
        } else if (key == SDLK_RETURN || key == SDLK_KP_ENTER ||
                   (key == SDLK_SPACE && !(s->expanded && searchable(s->field)))) {
            if (s->expanded) choose(a);
            else if (!e->key.repeat) activate(a,s->field);
        } else if (s->expanded) {
            switch (key) {
            case SDLK_UP: highlight(a,s->highlight-1); break;
            case SDLK_DOWN: highlight(a,s->highlight+1); break;
            case SDLK_HOME: highlight(a,0); break;
            case SDLK_END: highlight(a,total-1); break;
            case SDLK_PAGEUP: highlight(a,s->highlight-rows); break;
            case SDLK_PAGEDOWN: highlight(a,s->highlight+rows); break;
            case SDLK_BACKSPACE:
                if (searchable(s->field)) edit_search(a,NULL);
                break;
            }
        }
    } else if (e->type == SDL_EVENT_TEXT_INPUT && s->expanded && searchable(s->field)) {
        edit_search(a,e->text.text);
    }
    return true;
}

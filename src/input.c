#include "torden.h"

GhosttyMods modifiers(SDL_Keymod mod)
{
    return (mod & SDL_KMOD_SHIFT ? GHOSTTY_MODS_SHIFT : 0) |
           (mod & SDL_KMOD_CTRL ? GHOSTTY_MODS_CTRL : 0) |
           (mod & SDL_KMOD_ALT ? GHOSTTY_MODS_ALT : 0) |
           (mod & SDL_KMOD_GUI ? GHOSTTY_MODS_SUPER : 0);
}

static GhosttyKey physical_key(SDL_Scancode code)
{
    if (code >= SDL_SCANCODE_A && code <= SDL_SCANCODE_Z)
        return GHOSTTY_KEY_A + (code-SDL_SCANCODE_A);
    if (code >= SDL_SCANCODE_1 && code <= SDL_SCANCODE_9)
        return GHOSTTY_KEY_DIGIT_1 + (code-SDL_SCANCODE_1);
    if (code >= SDL_SCANCODE_F1 && code <= SDL_SCANCODE_F12)
        return GHOSTTY_KEY_F1 + (code-SDL_SCANCODE_F1);
    if (code >= SDL_SCANCODE_F13 && code <= SDL_SCANCODE_F24)
        return GHOSTTY_KEY_F13 + (code-SDL_SCANCODE_F13);
    switch (code) {
    case SDL_SCANCODE_0: return GHOSTTY_KEY_DIGIT_0;
    case SDL_SCANCODE_BACKSPACE: return GHOSTTY_KEY_BACKSPACE;
    case SDL_SCANCODE_RETURN: return GHOSTTY_KEY_ENTER;
    case SDL_SCANCODE_KP_ENTER: return GHOSTTY_KEY_NUMPAD_ENTER;
    case SDL_SCANCODE_TAB: return GHOSTTY_KEY_TAB;
    case SDL_SCANCODE_ESCAPE: return GHOSTTY_KEY_ESCAPE;
    case SDL_SCANCODE_SPACE: return GHOSTTY_KEY_SPACE;
    case SDL_SCANCODE_DELETE: return GHOSTTY_KEY_DELETE;
    case SDL_SCANCODE_INSERT: return GHOSTTY_KEY_INSERT;
    case SDL_SCANCODE_PAGEUP: return GHOSTTY_KEY_PAGE_UP;
    case SDL_SCANCODE_PAGEDOWN: return GHOSTTY_KEY_PAGE_DOWN;
    case SDL_SCANCODE_HOME: return GHOSTTY_KEY_HOME;
    case SDL_SCANCODE_END: return GHOSTTY_KEY_END;
    case SDL_SCANCODE_UP: return GHOSTTY_KEY_ARROW_UP;
    case SDL_SCANCODE_DOWN: return GHOSTTY_KEY_ARROW_DOWN;
    case SDL_SCANCODE_LEFT: return GHOSTTY_KEY_ARROW_LEFT;
    case SDL_SCANCODE_RIGHT: return GHOSTTY_KEY_ARROW_RIGHT;
    case SDL_SCANCODE_GRAVE: return GHOSTTY_KEY_BACKQUOTE;
    case SDL_SCANCODE_APOSTROPHE: return GHOSTTY_KEY_QUOTE;
    case SDL_SCANCODE_LEFTBRACKET: return GHOSTTY_KEY_BRACKET_LEFT;
    case SDL_SCANCODE_RIGHTBRACKET: return GHOSTTY_KEY_BRACKET_RIGHT;
    case SDL_SCANCODE_COMMA: return GHOSTTY_KEY_COMMA;
    case SDL_SCANCODE_PERIOD: return GHOSTTY_KEY_PERIOD;
    case SDL_SCANCODE_MINUS: return GHOSTTY_KEY_MINUS;
    case SDL_SCANCODE_EQUALS: return GHOSTTY_KEY_EQUAL;
    case SDL_SCANCODE_SEMICOLON: return GHOSTTY_KEY_SEMICOLON;
    case SDL_SCANCODE_SLASH: return GHOSTTY_KEY_SLASH;
    case SDL_SCANCODE_BACKSLASH: return GHOSTTY_KEY_BACKSLASH;
    default: return GHOSTTY_KEY_UNIDENTIFIED;
    }
}

void terminal_focus(App *a, bool focus)
{
    Terminal *t = &a->term;
    if (focus == t->focused) return;
    t->focused = focus;
    if (terminal_mode(a,GHOSTTY_MODE_FOCUS_EVENT)) {
        uint8_t bytes[16];
        size_t n;
        if (!ghostty_focus_encode(focus ? GHOSTTY_FOCUS_GAINED : GHOSTTY_FOCUS_LOST,
                                  bytes,sizeof(bytes),&n)) pty_send(bytes,n);
    }
    a->dirty = true;
}

void terminal_scroll(App *a, int rows)
{
    GhosttyTerminalScrollViewport scroll = {
        .tag = rows ? GHOSTTY_TERMINAL_SCROLL_VIEWPORT_DELTA : GHOSTTY_TERMINAL_SCROLL_VIEWPORT_BOTTOM,
        .value = {.delta = rows}
    };
    ghostty_terminal_scroll_viewport(a->term.vt,scroll);
    a->dirty = true;
}

static bool type_bytes(App *a, const void *bytes, size_t length)
{
    if (!length) return true;
    // At the prompt, the PTY echo is the first visible change. Don't paint
    // the old screen again while the shell is processing the keystroke.
    GhosttyTerminal vt = a->term.vt;
    GhosttySelection selection;
    bool active = false;
    if (!ghostty_terminal_get(vt,GHOSTTY_TERMINAL_DATA_SELECTION,&selection)) {
        ghostty_terminal_set(vt,GHOSTTY_TERMINAL_OPT_SELECTION,NULL);
        a->dirty = true;
    }
    ghostty_terminal_get(vt,GHOSTTY_TERMINAL_DATA_VIEWPORT_ACTIVE,&active);
    if (!active) terminal_scroll(a,0);
    return pty_send(bytes,length);
}

static bool copy(App *a)
{
    GhosttySelection selection;
    GhosttyFormatter formatter;
    if (ghostty_terminal_get(a->term.vt,GHOSTTY_TERMINAL_DATA_SELECTION,&selection) ||
        ghostty_formatter_terminal_new(NULL,&formatter,a->term.vt)) return false;
    bool unwrap = true;
    ghostty_formatter_set(formatter,GHOSTTY_FORMATTER_OPT_UNWRAP,&unwrap);
    uint8_t *bytes;
    size_t len;
    bool ok = false;
    if (!ghostty_formatter_set(formatter,GHOSTTY_FORMATTER_OPT_SELECTION,&selection) &&
        !ghostty_formatter_format_alloc(formatter,NULL,&bytes,&len)) {
        char *s = SDL_strndup((const char *)bytes,len);
        if (s) ok = SDL_SetClipboardText(s);
        SDL_free(s);
        ghostty_free(NULL,bytes,len);
    }
    ghostty_formatter_free(formatter);
    return ok;
}

static bool confirm_paste(App *a)
{
    const SDL_MessageBoxButtonData buttons[] = {
        {SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT | SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT,0,"Cancel"},
        {0,1,"Paste"}
    };
    SDL_MessageBoxData dialog = {
        .flags = SDL_MESSAGEBOX_WARNING, .window = a->window,
        .title = "Paste multiple lines?",
        .message = "This paste contains line breaks that may run commands immediately.",
        .numbuttons = COUNT(buttons), .buttons = buttons
    };
    int chosen = 0;
    return SDL_ShowMessageBox(&dialog,&chosen) && chosen == 1;
}

static void paste(App *a)
{
    char *s = SDL_GetClipboardText();
    if (!s) return;
    size_t n = strlen(s), written = 0;
    bool bracketed = terminal_mode(a,GHOSTTY_MODE_BRACKETED_PASTE);
    uint8_t *buf = NULL;
    bool ok = true;
    if (n > MAX_PASTE) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_WARNING,"Torden","Paste exceeds 8 MiB.",a->window);
    } else if (n && (bracketed || !strpbrk(s,"\r\n") || confirm_paste(a))) {
        // The encoder strips embedded escapes, including paste terminators.
        buf = SDL_malloc(n+32);
        ok = buf && !ghostty_paste_encode(s,n,bracketed,buf,n+32,&written);
    }
    // Release the source before the PTY takes its own copy of a large paste.
    SDL_free(s);
    if (!ok || (written && !type_bytes(a,buf,written)))
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR,"Torden","Could not queue the paste.",a->window);
    SDL_free(buf);
}

static uint8_t keyboard_flags(const Terminal *t)
{
    uint8_t flags = 0;
    ghostty_terminal_get(t->vt,GHOSTTY_TERMINAL_DATA_KITTY_KEYBOARD_FLAGS,&flags);
    return flags;
}

#ifndef __APPLE__
static bool image_clipboard(void)
{
    return !SDL_HasClipboardText() &&
           (SDL_HasClipboardData("image/png") || SDL_HasClipboardData("image/bmp") ||
            SDL_HasClipboardData("image/jpeg") || SDL_HasClipboardData("image/webp"));
}
#endif

static void keyboard(App *a, const SDL_KeyboardEvent *e)
{
    Terminal *t = &a->term;
#ifndef __APPLE__
    // Image-aware TUIs read the clipboard themselves on Ctrl+V. Use the
    // same key encoder for Shift+Insert, including Kitty repeats and release.
    SDL_KeyboardEvent mapped;
    if (e->key == SDLK_INSERT) {
        if (e->down && !e->repeat)
            t->image_insert = modifiers(e->mod) == GHOSTTY_MODS_SHIFT && image_clipboard();
        if (t->image_insert) {
            t->image_insert = e->down;
            mapped = *e;
            mapped.key = SDLK_V;
            mapped.scancode = SDL_SCANCODE_V;
            mapped.mod = SDL_KMOD_LCTRL;
            e = &mapped;
        }
    }
#endif
    GhosttyMods mods = modifiers(e->mod);
    bool ctrl = (mods & GHOSTTY_MODS_CTRL) != 0, shift = (mods & GHOSTTY_MODS_SHIFT) != 0;
#ifdef __APPLE__
    // Reserve Command for the app; Control-C/V/A belong to the PTY.
    bool command = (e->mod & SDL_KMOD_GUI) != 0;
    if (command && !e->down) return;
#endif
    if (e->down) {
        if (e->key == SDLK_ESCAPE && t->selecting) { terminal_cancel_drag(a); return; }
#ifdef __APPLE__
        if (command && e->key == SDLK_C) { copy(a); return; }
        if (command && e->key == SDLK_V) { paste(a); return; }
        bool select_all = command && e->key == SDLK_A;
#else
        if (ctrl && e->key == SDLK_C && (copy(a) || shift)) return;
        if (ctrl && e->key == SDLK_INSERT) { copy(a); return; }
        if ((ctrl && e->key == SDLK_V) || (shift && e->key == SDLK_INSERT)) {
            GhosttyTerminalScreen screen = GHOSTTY_TERMINAL_SCREEN_PRIMARY;
            ghostty_terminal_get(t->vt,GHOSTTY_TERMINAL_DATA_ACTIVE_SCREEN,&screen);
            if (shift || screen == GHOSTTY_TERMINAL_SCREEN_PRIMARY) { paste(a); return; }
        }
        bool select_all = ctrl && shift && e->key == SDLK_A;
#endif
        if (select_all) {
            GhosttySelection all;
            if (!ghostty_terminal_select_all(t->vt,&all))
                ghostty_terminal_set(t->vt,GHOSTTY_TERMINAL_OPT_SELECTION,&all);
            a->dirty = true;
            return;
        }
        if (shift && (e->key == SDLK_PAGEUP || e->key == SDLK_PAGEDOWN)) {
            terminal_scroll(a,(e->key == SDLK_PAGEUP ? -1 : 1) * (t->rows-1));
            return;
        }
    }

#ifdef __APPLE__
    if (command) return;
#endif
    GhosttyKey key = physical_key(e->scancode);
    if (key == GHOSTTY_KEY_UNIDENTIFIED) return;
    uint8_t flags = keyboard_flags(t);
    if (!e->down && !(flags & GHOSTTY_KITTY_KEY_REPORT_EVENTS)) return;
    SDL_Keycode base = SDL_GetKeyFromScancode(e->scancode,SDL_KMOD_NONE,false);
    bool printable = base >= 32 && base != 127 && base <= 0x10ffff;
#ifdef __APPLE__
    // Cocoa sends Option-composed characters through SDL_TEXT_INPUT.
    if (printable && !ctrl && (e->mod & SDL_KMOD_ALT) && !(flags & GHOSTTY_KITTY_KEY_REPORT_ALL)) return;
#endif
    // SDL_TEXT_INPUT carries composed Unicode. Avoid sending the physical
    // key a second time unless the application requested the full protocol.
    if (printable && !(mods & (GHOSTTY_MODS_CTRL|GHOSTTY_MODS_ALT|GHOSTTY_MODS_SUPER)) &&
        !(flags & GHOSTTY_KITTY_KEY_REPORT_ALL)) return;
    if (ctrl && (e->mod & SDL_KMOD_RALT) && printable) return;
    ghostty_key_encoder_set_from_terminal(t->keyboard,t->vt);
    ghostty_key_event_set_action(t->key,!e->down ? GHOSTTY_KEY_ACTION_RELEASE :
                                 e->repeat ? GHOSTTY_KEY_ACTION_REPEAT : GHOSTTY_KEY_ACTION_PRESS);
    ghostty_key_event_set_key(t->key,key);
    ghostty_key_event_set_mods(t->key,mods);
    ghostty_key_event_set_unshifted_codepoint(t->key,printable ? base : 0);
    char utf8[5] = {0};
    if (printable) SDL_UCS4ToUTF8(SDL_GetKeyFromScancode(e->scancode,e->mod,false),utf8);
    ghostty_key_event_set_utf8(t->key,(GhosttyString){(const uint8_t *)utf8,strlen(utf8)});
    uint8_t bytes[256];
    size_t written;
    if (!ghostty_key_encoder_encode(t->keyboard,t->key,bytes,sizeof(bytes),&written))
        type_bytes(a,bytes,written);
}

static bool grid_ref(App *a, int x, int y, GhosttyGridRef *ref)
{
    GhosttyPoint pt = {.tag = GHOSTTY_POINT_TAG_VIEWPORT,
        .value = {.coordinate = {.x=(uint16_t)x,.y=(uint32_t)y}}};
    return !ghostty_terminal_grid_ref(a->term.vt,pt,ref);
}

static void selection(App *a, int clicks)
{
    Terminal *t = &a->term;
    int col = SDL_clamp((a->mx-t->x)/a->fonts.cw,0,t->cols-1);
    int row = SDL_clamp((a->my-t->y)/a->fonts.ch,0,t->rows-1);
    GhosttySelection sel = {0};
    if (!grid_ref(a,col,row,&sel.end)) return;
    if (clicks) {
        t->anchor_x = col;
        t->anchor_y = row;
        t->moved = false;
        t->selecting = true;
        host_capture(true);
        if (clicks == 1) {
            ghostty_terminal_set(t->vt,GHOSTTY_TERMINAL_OPT_SELECTION,NULL);
            a->dirty = true;
            return;
        } else if (clicks == 2) {
            GhosttyTerminalSelectWordOptions opt = GHOSTTY_INIT_SIZED(GhosttyTerminalSelectWordOptions);
            opt.ref = sel.end;
            if (ghostty_terminal_select_word(t->vt,&opt,&sel)) return;
        } else {
            GhosttyTerminalSelectLineOptions opt = GHOSTTY_INIT_SIZED(GhosttyTerminalSelectLineOptions);
            opt.ref = sel.end;
            if (ghostty_terminal_select_line(t->vt,&opt,&sel)) return;
        }
    } else {
        if (col == t->anchor_x && row == t->anchor_y && !t->moved) return;
        t->moved = true;
        if (!grid_ref(a,t->anchor_x,t->anchor_y,&sel.start)) return;
    }
    ghostty_terminal_set(t->vt,GHOSTTY_TERMINAL_OPT_SELECTION,&sel);
    a->dirty = true;
}

static void send_mouse(Terminal *t, bool hover)
{
    // Resolve tracking at delivery: a program may have changed modes while
    // the last motion was pending. This also resets Ghostty's cell tracker.
    ghostty_mouse_encoder_set_from_terminal(t->mouse,t->vt);
    uint8_t data[sizeof(t->hover.bytes)];
    size_t len;
    if (ghostty_mouse_encoder_encode(t->mouse,t->pointer,data,sizeof(data),&len) || !len) return;
    if (hover) {
        // Compare wire reports so changes to modifiers and format count too.
        Hover *h = &t->hover;
        if (len == h->len && !memcmp(data,h->bytes,len)) return;
        memcpy(h->bytes,data,len);
        h->len = len;
        h->next = SDL_GetTicks()+4;
    }
    pty_send(data,len);
}

// A busy TUI can repaint for every mouse report. Send the latest cell at
// most once per 4 ms and wake for the final position if the mouse stops.
// A zero timeout flushes it before a click, wheel event or keystroke.
int terminal_hover_wait(Terminal *t, int timeout)
{
    Hover *h = &t->hover;
    if (!h->pending) return timeout;
    Uint64 now = SDL_GetTicks();
    if (timeout && now < h->next) return SDL_min(timeout,(int)(h->next-now)+1);
    h->pending = false;
    send_mouse(t,true);
    return timeout;
}

static void report_mouse(App *a, GhosttyMouseAction action, GhosttyMouseButton button)
{
    Terminal *t = &a->term;
    bool down = t->sent_button != 0;
    ghostty_mouse_encoder_set(t->mouse,GHOSTTY_MOUSE_ENCODER_OPT_ANY_BUTTON_PRESSED,&down);
    ghostty_mouse_event_set_action(t->pointer,action);
    if (button) ghostty_mouse_event_set_button(t->pointer,button);
    else ghostty_mouse_event_clear_button(t->pointer);
    ghostty_mouse_event_set_mods(t->pointer,modifiers(SDL_GetModState()));
    ghostty_mouse_event_set_position(t->pointer,(GhosttyMousePosition){
        (float)SDL_max(0,a->mx-t->x),(float)SDL_max(0,a->my-t->y)});
    if (action == GHOSTTY_MOUSE_ACTION_MOTION && !down &&
        !terminal_mode(a,GHOSTTY_MODE_MOUSE_FORMAT_SGR_PIXELS)) {
        t->hover.pending = true;
        return;
    }
    t->hover = (Hover){0};
    send_mouse(t,false);
}

void terminal_cancel_drag(App *a)
{
    a->term.hover = (Hover){0};
    if (a->term.selecting) {
        a->term.selecting = false;
        host_capture(false);
    }
    if (a->term.sent_button) {
        report_mouse(a,GHOSTTY_MOUSE_ACTION_RELEASE,a->term.sent_button);
        a->term.sent_button = 0;
    }
}

void terminal_input(App *a, const SDL_Event *e)
{
    Terminal *t = &a->term;
    if (e->type != SDL_EVENT_MOUSE_MOTION && (t->hover.len || t->hover.pending)) {
        terminal_hover_wait(t,0);
        t->hover = (Hover){0};
    }
    if (e->type == SDL_EVENT_KEY_DOWN || e->type == SDL_EVENT_KEY_UP) {
        keyboard(a,&e->key);
    } else if (e->type == SDL_EVENT_TEXT_INPUT) {
        if (!(keyboard_flags(t) & GHOSTTY_KITTY_KEY_REPORT_ALL))
            type_bytes(a,e->text.text,strlen(e->text.text));
    } else if (e->type >= SDL_EVENT_MOUSE_MOTION && e->type <= SDL_EVENT_MOUSE_WHEEL) {
        bool tracking = false;
        ghostty_terminal_get(t->vt,GHOSTTY_TERMINAL_DATA_MOUSE_TRACKING,&tracking);
        tracking = tracking && !(SDL_GetModState() & SDL_KMOD_SHIFT);
        if (e->type == SDL_EVENT_MOUSE_BUTTON_UP) {
            if (e->button.button == SDL_BUTTON_LEFT || t->sent_button) terminal_cancel_drag(a);
        } else if (e->type == SDL_EVENT_MOUSE_MOTION) {
            if (t->selecting) {
                if (!(e->motion.state & SDL_BUTTON_LMASK)) terminal_cancel_drag(a);
                else selection(a,0);
            } else if (tracking) report_mouse(a,GHOSTTY_MOUSE_ACTION_MOTION,t->sent_button);
        } else if (e->type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
            if (tracking) {
                t->sent_button = e->button.button == SDL_BUTTON_LEFT ? GHOSTTY_MOUSE_BUTTON_LEFT :
                    e->button.button == SDL_BUTTON_RIGHT ? GHOSTTY_MOUSE_BUTTON_RIGHT : GHOSTTY_MOUSE_BUTTON_MIDDLE;
                report_mouse(a,GHOSTTY_MOUSE_ACTION_PRESS,t->sent_button);
            } else if (e->button.button == SDL_BUTTON_LEFT) selection(a,SDL_max(1,e->button.clicks));
            else if (e->button.button == SDL_BUTTON_RIGHT && !copy(a)) paste(a);
        } else {
            int delta = (int)SDL_roundf(e->wheel.y * 3);
            if (tracking) {
                for (int i=0; i<SDL_min(SDL_abs(delta),64); ++i)
                    report_mouse(a,GHOSTTY_MOUSE_ACTION_PRESS,delta > 0 ? GHOSTTY_MOUSE_BUTTON_FOUR :
                                 GHOSTTY_MOUSE_BUTTON_FIVE);
            } else if (delta) terminal_scroll(a,-delta);
        }
    }
}

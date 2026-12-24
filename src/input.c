#include "torden.h"

GhosttyMods modifiers(fj_mod mod)
{
    return (mod & FJ_SHIFT ? GHOSTTY_MODS_SHIFT : 0) |
           (mod & FJ_CTRL ? GHOSTTY_MODS_CTRL : 0) |
           (mod & FJ_ALT ? GHOSTTY_MODS_ALT : 0) |
           (mod & FJ_SUPER ? GHOSTTY_MODS_SUPER : 0);
}

static GhosttyKey physical_key(fj_scan code)
{
    if (code >= FJ_SCAN_A && code <= FJ_SCAN_Z)
        return GHOSTTY_KEY_A + (code-FJ_SCAN_A);
    if (code >= FJ_SCAN_1 && code <= FJ_SCAN_9)
        return GHOSTTY_KEY_DIGIT_1 + (code-FJ_SCAN_1);
    if (code >= FJ_SCAN_F1 && code <= FJ_SCAN_F12)
        return GHOSTTY_KEY_F1 + (code-FJ_SCAN_F1);
    if (code >= FJ_SCAN_F13 && code <= FJ_SCAN_F24)
        return GHOSTTY_KEY_F13 + (code-FJ_SCAN_F13);
    switch (code) {
    case FJ_SCAN_0: return GHOSTTY_KEY_DIGIT_0;
    case FJ_SCAN_BACKSPACE: return GHOSTTY_KEY_BACKSPACE;
    case FJ_SCAN_ENTER: return GHOSTTY_KEY_ENTER;
    case FJ_SCAN_KP_ENTER: return GHOSTTY_KEY_NUMPAD_ENTER;
    case FJ_SCAN_TAB: return GHOSTTY_KEY_TAB;
    case FJ_SCAN_ESCAPE: return GHOSTTY_KEY_ESCAPE;
    case FJ_SCAN_SPACE: return GHOSTTY_KEY_SPACE;
    case FJ_SCAN_DELETE: return GHOSTTY_KEY_DELETE;
    case FJ_SCAN_INSERT: return GHOSTTY_KEY_INSERT;
    case FJ_SCAN_PAGEUP: return GHOSTTY_KEY_PAGE_UP;
    case FJ_SCAN_PAGEDOWN: return GHOSTTY_KEY_PAGE_DOWN;
    case FJ_SCAN_HOME: return GHOSTTY_KEY_HOME;
    case FJ_SCAN_END: return GHOSTTY_KEY_END;
    case FJ_SCAN_UP: return GHOSTTY_KEY_ARROW_UP;
    case FJ_SCAN_DOWN: return GHOSTTY_KEY_ARROW_DOWN;
    case FJ_SCAN_LEFT: return GHOSTTY_KEY_ARROW_LEFT;
    case FJ_SCAN_RIGHT: return GHOSTTY_KEY_ARROW_RIGHT;
    case FJ_SCAN_GRAVE: return GHOSTTY_KEY_BACKQUOTE;
    case FJ_SCAN_APOSTROPHE: return GHOSTTY_KEY_QUOTE;
    case FJ_SCAN_LEFTBRACKET: return GHOSTTY_KEY_BRACKET_LEFT;
    case FJ_SCAN_RIGHTBRACKET: return GHOSTTY_KEY_BRACKET_RIGHT;
    case FJ_SCAN_COMMA: return GHOSTTY_KEY_COMMA;
    case FJ_SCAN_PERIOD: return GHOSTTY_KEY_PERIOD;
    case FJ_SCAN_MINUS: return GHOSTTY_KEY_MINUS;
    case FJ_SCAN_EQUALS: return GHOSTTY_KEY_EQUAL;
    case FJ_SCAN_SEMICOLON: return GHOSTTY_KEY_SEMICOLON;
    case FJ_SCAN_SLASH: return GHOSTTY_KEY_SLASH;
    case FJ_SCAN_BACKSLASH: return GHOSTTY_KEY_BACKSLASH;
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
    if (!pty_send(bytes,length)) return false;
    // The echo may arrive just after a bulk frame has been submitted.
    a->term.input_until = ticks()+4;
    return true;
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
        char *s = len <= MAX_PASTE ? malloc(len+1) : NULL;
        if (s) {
            memcpy(s,bytes,len);
            s[len] = 0;
            ok = fj_clipboard_set(a->events,s);
        }
        free(s);
        ghostty_free(NULL,bytes,len);
    }
    ghostty_formatter_free(formatter);
    return ok;
}

static void paste(App *a)
{
    if (!a->paste_requested) a->paste_requested = fj_clipboard_request(a->window);
}

static void send_paste(App *a, const char *s, bool confirmed)
{
    if (!s || !*s) return;
    size_t n = strlen(s), written = 0;
    bool bracketed = terminal_mode(a,GHOSTTY_MODE_BRACKETED_PASTE);
    if (n > MAX_PASTE) {
        a->notice = "Paste exceeds 8 MiB.";
    } else if (!confirmed && !bracketed && strpbrk(s,"\r\n")) {
        a->pending_paste = strdup(s);
        a->notice = a->pending_paste ? "Paste multiple lines?" : "Could not queue the paste.";
    } else {
        // The encoder sanitizes its input in place. Keep the borrowed event
        // immutable and leave room for bracketed paste terminators.
        uint8_t *buf = malloc(n*2+32);
        char *input = buf ? (char *)buf+n+32 : NULL;
        if (input) memcpy(input,s,n);
        bool ok = buf && !ghostty_paste_encode(input,n,bracketed,buf,n+32,&written);
        if (!ok || (written && !type_bytes(a,buf,written))) a->notice = "Could not queue the paste.";
        free(buf);
    }
    if (a->notice) {
        terminal_cancel_drag(a);
        a->dirty = true;
    }
}

static fj_rect paste_button(const App *a)
{
    return (fj_rect){a->width/2+px(a,6),a->height/2+px(a,16),px(a,94),px(a,30)};
}

void draw_notice(App *a)
{
    int cx = a->width/2, cy = a->height/2;
    fj_rect box = {cx-px(a,185),cy-px(a,64),px(a,370),px(a,128)};
    fill(a,box,0x27303b);
    ui_text(a,a->notice,box.x+px(a,20),cy-px(a,40),0xffffff);
    fj_rect yes = paste_button(a);
    if (a->pending_paste) {
        ui_text(a,"Line breaks may run commands.",box.x+px(a,20),cy-px(a,13),0xffcc88);
        fill(a,yes,0x19567a);
        ui_text(a,"Paste",yes.x+px(a,22),yes.y+yes.h/2,0xffffff);
    }
    yes.x -= yes.w+px(a,12);
    fill(a,yes,0x48515d);
    ui_text(a,a->pending_paste ? "Cancel" : "Close",yes.x+px(a,20),yes.y+yes.h/2,0xffffff);
}

void dismiss_notice(App *a)
{
    free(a->pending_paste);
    a->pending_paste = NULL;
    a->notice = NULL;
    a->term.grid.valid = false;
    a->shortcuts = (ShortcutState){0};
    a->dirty = true;
}

void handle_notice(App *a, const fj_event *e)
{
    if (e->type == FJ_KEY_DOWN && !e->key.repeat &&
        (e->key.scan == FJ_SCAN_ESCAPE || e->key.scan == FJ_SCAN_ENTER)) dismiss_notice(a);
    if (e->type != FJ_MOUSE_DOWN || e->mouse.button != FJ_BUTTON_LEFT) return;
    fj_rect yes = paste_button(a);
    bool paste_now = a->pending_paste && e->mouse.x >= yes.x && e->mouse.x < yes.x+yes.w &&
                     e->mouse.y >= yes.y && e->mouse.y < yes.y+yes.h;
    char *text = a->pending_paste;
    a->pending_paste = NULL;
    dismiss_notice(a);
    if (paste_now) send_paste(a,text,true);
    free(text);
}

static uint8_t keyboard_flags(const Terminal *t)
{
    uint8_t flags = 0;
    ghostty_terminal_get(t->vt,GHOSTTY_TERMINAL_DATA_KITTY_KEYBOARD_FLAGS,&flags);
    return flags;
}

static void keyboard(App *a, const fj_key_event *e, bool forward)
{
    Terminal *t = &a->term;
    GhosttyMods mods = modifiers(e->mods);
    bool ctrl = (mods & GHOSTTY_MODS_CTRL) != 0, shift = (mods & GHOSTTY_MODS_SHIFT) != 0;
#ifdef __APPLE__
    // Reserve Command for the app; Control-C/V/A belong to the PTY.
    bool command = (e->mods & FJ_SUPER) != 0;
    if (command && !e->down) return;
#endif
    if (e->down && !forward) {
        if (e->key == FJ_SPECIAL(FJ_SCAN_ESCAPE) && t->selecting) { terminal_cancel_drag(a); return; }
#ifdef __APPLE__
        if (command && e->key == 'c') { copy(a); return; }
        if (command && e->key == 'v') { paste(a); return; }
        bool select_all = command && e->key == 'a';
#else
        if (ctrl && e->key == 'c' && (copy(a) || shift)) return;
        if (ctrl && e->key == FJ_SPECIAL(FJ_SCAN_INSERT)) { copy(a); return; }
        if ((ctrl && e->key == 'v') || (shift && e->key == FJ_SPECIAL(FJ_SCAN_INSERT))) {
            GhosttyTerminalScreen screen = GHOSTTY_TERMINAL_SCREEN_PRIMARY;
            ghostty_terminal_get(t->vt,GHOSTTY_TERMINAL_DATA_ACTIVE_SCREEN,&screen);
            if (shift || screen == GHOSTTY_TERMINAL_SCREEN_PRIMARY) { paste(a); return; }
        }
        bool select_all = ctrl && shift && e->key == 'a';
#endif
        if (select_all) {
            GhosttySelection all;
            if (!ghostty_terminal_select_all(t->vt,&all))
                ghostty_terminal_set(t->vt,GHOSTTY_TERMINAL_OPT_SELECTION,&all);
            a->dirty = true;
            return;
        }
        if (shift && (e->key == FJ_SPECIAL(FJ_SCAN_PAGEUP) || e->key == FJ_SPECIAL(FJ_SCAN_PAGEDOWN))) {
            terminal_scroll(a,(e->key == FJ_SPECIAL(FJ_SCAN_PAGEUP) ? -1 : 1) * (t->size.rows-1));
            return;
        }
    }

#ifdef __APPLE__
    if (command) return;
#endif
    GhosttyKey key = physical_key(e->scan);
    if (key == GHOSTTY_KEY_UNIDENTIFIED) return;
    uint8_t flags = keyboard_flags(t);
    if (!e->down && !(flags & GHOSTTY_KITTY_KEY_REPORT_EVENTS)) return;
    fj_key base = e->key;
    bool printable = base >= 32 && base != 127 && base <= 0x10ffff;
#ifdef __APPLE__
    // Cocoa sends Option-composed characters through FJ_TEXT.
    if (printable && !ctrl && (e->mods & FJ_ALT) && !(flags & GHOSTTY_KITTY_KEY_REPORT_ALL)) return;
#endif
    // FJ_TEXT carries composed Unicode. Avoid sending the physical
    // key a second time unless the application requested the full protocol.
    if (printable && !(mods & (GHOSTTY_MODS_CTRL|GHOSTTY_MODS_ALT|GHOSTTY_MODS_SUPER)) &&
        !(flags & GHOSTTY_KITTY_KEY_REPORT_ALL)) return;
    if (((ctrl && (e->mods & FJ_RALT)) || (e->mods & FJ_ALTGR)) && printable) return;
    ghostty_key_encoder_set_from_terminal(t->keyboard,t->vt);
    ghostty_key_event_set_action(t->key,!e->down ? GHOSTTY_KEY_ACTION_RELEASE :
                                 e->repeat ? GHOSTTY_KEY_ACTION_REPEAT : GHOSTTY_KEY_ACTION_PRESS);
    ghostty_key_event_set_key(t->key,key);
    ghostty_key_event_set_mods(t->key,mods);
    ghostty_key_event_set_unshifted_codepoint(t->key,printable ? base : 0);
    char utf8[5] = {0};
    if (printable && e->symbol <= 0x10ffff) fj_utf8_encode(e->symbol,utf8);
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
    int col = CLAMP((a->mx-t->x)/a->fonts.cw,0,MIN(t->cols,t->size.cols)-1);
    int row = CLAMP((a->my-t->y)/a->fonts.ch,0,MIN(t->rows,t->size.rows)-1);
    GhosttySelection sel = {0};
    if (!grid_ref(a,col,row,&sel.end)) return;
    if (clicks) {
        t->anchor_x = col;
        t->anchor_y = row;
        t->moved = false;
        t->selecting = true;
        fj_capture(a->window,true);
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
        h->next = ticks()+4;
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
    uint64_t now = ticks();
    if (timeout && now < h->next) return MIN(timeout,(int)(h->next-now)+1);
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
    ghostty_mouse_event_set_mods(t->pointer,modifiers(t->mods));
    ghostty_mouse_event_set_position(t->pointer,(GhosttyMousePosition){
        (float)MAX(0,a->mx-t->x),(float)MAX(0,a->my-t->y)});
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
        fj_capture(a->window,false);
    }
    if (a->term.sent_button) {
        report_mouse(a,GHOSTTY_MOUSE_ACTION_RELEASE,a->term.sent_button);
        a->term.sent_button = 0;
    }
}

void terminal_input(App *a, const fj_event *e)
{
    Terminal *t = &a->term;
    if (e->type != FJ_MOUSE_MOVE && (t->hover.len || t->hover.pending)) {
        terminal_hover_wait(t,0);
        t->hover = (Hover){0};
    }
    if (e->type == FJ_CLIPBOARD) {
        if (!a->paste_requested) return;
        a->paste_requested = false;
#ifndef __APPLE__
        if (e->clipboard.image) {
            // Image-aware TUIs retrieve the image themselves on Ctrl+V.
            fj_key_event v = {FJ_SCAN_V,'v','v',FJ_LCTRL,true,false};
            keyboard(a,&v,true);
            v.down = false;
            keyboard(a,&v,true);
            return;
        }
#endif
        send_paste(a,e->clipboard.text,false);
    } else if (e->type == FJ_KEY_DOWN || e->type == FJ_KEY_UP) {
        keyboard(a,&e->key,false);
    } else if (e->type == FJ_TEXT) {
        if (!(keyboard_flags(t) & GHOSTTY_KITTY_KEY_REPORT_ALL))
            type_bytes(a,e->text,strlen(e->text));
    } else if (e->type >= FJ_MOUSE_MOVE && e->type <= FJ_WHEEL) {
        bool tracking = false;
        ghostty_terminal_get(t->vt,GHOSTTY_TERMINAL_DATA_MOUSE_TRACKING,&tracking);
        t->mods = e->mods;
        tracking = tracking && !(t->mods & FJ_SHIFT);
        if (e->type == FJ_MOUSE_UP) {
            if (e->mouse.button == FJ_BUTTON_LEFT || t->sent_button) terminal_cancel_drag(a);
        } else if (e->type == FJ_MOUSE_MOVE) {
            if (t->selecting) {
                if (!(e->mouse.buttons & FJ_BUTTON_MASK(FJ_BUTTON_LEFT))) terminal_cancel_drag(a);
                else selection(a,0);
            } else if (tracking) report_mouse(a,GHOSTTY_MOUSE_ACTION_MOTION,t->sent_button);
        } else if (e->type == FJ_MOUSE_DOWN) {
            if (tracking) {
                t->sent_button = e->mouse.button == FJ_BUTTON_LEFT ? GHOSTTY_MOUSE_BUTTON_LEFT :
                    e->mouse.button == FJ_BUTTON_RIGHT ? GHOSTTY_MOUSE_BUTTON_RIGHT : GHOSTTY_MOUSE_BUTTON_MIDDLE;
                report_mouse(a,GHOSTTY_MOUSE_ACTION_PRESS,t->sent_button);
            } else if (e->mouse.button == FJ_BUTTON_LEFT) selection(a,MAX(1,e->mouse.clicks));
            else if (e->mouse.button == FJ_BUTTON_RIGHT && !copy(a)) paste(a);
        } else {
            int delta = (int)roundf(e->mouse.dy * 3);
            if (tracking) {
                for (int i=0; i<MIN(abs(delta),64); ++i)
                    report_mouse(a,GHOSTTY_MOUSE_ACTION_PRESS,delta > 0 ? GHOSTTY_MOUSE_BUTTON_FOUR :
                                 GHOSTTY_MOUSE_BUTTON_FIVE);
            } else if (delta) terminal_scroll(a,-delta);
        }
    }
}

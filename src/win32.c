#include <windows.h>
#include <commctrl.h>
#include <conpty.h>
#include <wchar.h>
#include "torden.h"

static struct {
    HANDLE input, output;
    HPCON console;
    SRWLOCK lock;
    uint8_t partial[8192]; // One Kitty chunk (4096 base64 bytes plus controls).
    int held;
    bool awaiting_position;
} host;

static COORD dimensions(GridSize s) { return (COORD){ (SHORT)s.cols, (SHORT)s.rows }; }

static void close_handle(HANDLE *h)
{
    if (*h) CloseHandle(*h);
    *h = NULL;
}

static void add_executable(Shells *shells, const char *name, const wchar_t *path, const char *args)
{
    if (!((path[0] && path[1] == L':' && (path[2] == L'\\' || path[2] == L'/')) ||
          (path[0] == L'\\' && path[1] == L'\\'))) return;
    DWORD attributes = GetFileAttributesW(path);
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY)) return;
    char *utf8 = SDL_iconv_wchar_utf8(path);
    shell_add(shells,name,utf8,args);
    SDL_free(utf8);
}

// SHELL can be a name or a Windows/MSYS path. Match it to a detected
// executable; never treat an environment string as a command line.
static void prefer_shell(Shells *shells, const char *value)
{
    if (!value || !*value) return;
    const char *name = value;
    for (const char *p=value; *p; ++p)
        if (*p == '\\' || *p == '/') name = p+1;
    size_t len = strlen(name);
    for (int i=0; i<shells->count; ++i) {
        const char *exe = strrchr(shells->items[i].path,'\\');
        if (!exe) continue;
        ++exe;
        if (!SDL_strcasecmp(exe,name) ||
            (strlen(exe) == len+4 && !SDL_strncasecmp(exe,name,len) && !SDL_strcasecmp(exe+len,".exe"))) {
            shells->automatic = i;
            return;
        }
    }
}

void system_shells(Shells *shells)
{
    wchar_t path[32768];
    DWORD n = GetEnvironmentVariableW(L"PATH",path,COUNT(path));
    if (n && n < COUNT(path)) {
        // Skip empty and relative PATH entries. Opening a project directory
        // must never select a pwsh.exe from that directory by accident.
        wchar_t pwsh[32768], *next = NULL;
        for (wchar_t *dir=wcstok_s(path,L";",&next); dir; dir=wcstok_s(NULL,L";",&next)) {
            size_t len = wcslen(dir);
            if (len >= 2 && dir[0] == L'"' && dir[len-1] == L'"') {
                dir[len-1] = 0;
                ++dir;
            }
            if (swprintf(pwsh,COUNT(pwsh),L"%ls\\pwsh.exe",dir) < 0) continue;
            add_executable(shells,"PowerShell 7",pwsh," -NoLogo");
            if (shells->count) break;
        }
    }
    n = ExpandEnvironmentStringsW(L"%ProgramFiles%\\PowerShell\\7\\pwsh.exe",path,COUNT(path));
    if (n && n <= COUNT(path)) add_executable(shells,"PowerShell 7",path," -NoLogo");

    n = GetSystemDirectoryW(path,COUNT(path));
    if (n && n < COUNT(path)-64) {
        wcscpy(path+n,L"\\WindowsPowerShell\\v1.0\\powershell.exe");
        add_executable(shells,"Windows PowerShell",path," -NoLogo");
        wcscpy(path+n,L"\\cmd.exe");
        add_executable(shells,"Command Prompt",path,"");
    }
    n = ExpandEnvironmentStringsW(L"%ProgramFiles%\\Git\\bin\\bash.exe",path,COUNT(path));
    if (n && n <= COUNT(path)) add_executable(shells,"Git Bash",path," --login -i");
    n = ExpandEnvironmentStringsW(L"%LOCALAPPDATA%\\Programs\\Git\\bin\\bash.exe",path,COUNT(path));
    if (n && n <= COUNT(path)) add_executable(shells,"Git Bash",path," --login -i");

    // ComSpec normally points to cmd.exe even on PowerShell desktops.
    // With no interactive preference, keep Torden's PowerShell-first order.
    prefer_shell(shells,SDL_getenv("SHELL"));
}

bool host_open(GridSize size, const Shell *selected, const char *directory)
{
    HANDLE read_end = NULL, write_end = NULL;
    PROCESS_INFORMATION process = {0};
    STARTUPINFOEXW si = {0};
    SIZE_T bytes = 0;
    bool initialized = false, ok = false;
    wchar_t shell[32768], cmd[32768], cwd[32768];
    if (!CreatePipe(&read_end, &host.input, NULL, 0) ||
        !CreatePipe(&host.output, &write_end, NULL, 0)) goto done;
    // Use the bundled host: older in-box consoles discard Kitty graphics.
    if (FAILED(ConptyCreatePseudoConsole(dimensions(size),read_end,write_end,0,&host.console))) goto done;
    close_handle(&read_end);
    close_handle(&write_end);
    si.StartupInfo.cb = sizeof(si);
    InitializeProcThreadAttributeList(NULL, 1, 0, &bytes);
    si.lpAttributeList = SDL_malloc(bytes);
    if (!si.lpAttributeList || !InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &bytes)) goto done;
    initialized = true;
    if (!UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE,
                                   host.console, sizeof(host.console), NULL, NULL)) goto done;
    if (!MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,selected->path,-1,shell,COUNT(shell))) goto done;
    if (swprintf(cmd,COUNT(cmd),L"\"%ls\"%hs",shell,selected->args) < 0) goto done;
    DWORD n;
    if (directory) {
        n = MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,directory,-1,cwd,COUNT(cwd));
        if (!n) goto done;
        --n; // MultiByteToWideChar includes the trailing NUL.
        // Git Bash otherwise changes to HOME during login.
        if (!strcmp(selected->name,"Git Bash")) SetEnvironmentVariableW(L"CHERE_INVOKING",L"1");
    } else n = GetEnvironmentVariableW(L"USERPROFILE",cwd,COUNT(cwd));
    if (!CreateProcessW(shell, cmd, NULL, NULL, FALSE, EXTENDED_STARTUPINFO_PRESENT,
                        NULL, n && n < COUNT(cwd) ? cwd : NULL, &si.StartupInfo, &process)) goto done;
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    ConptyReleasePseudoConsole(host.console);
    ok = true;
done:
    if (!ok) SDL_SetError("Could not start the Windows shell (error %lu).", GetLastError());
    if (initialized) DeleteProcThreadAttributeList(si.lpAttributeList);
    SDL_free(si.lpAttributeList);
    close_handle(&read_end);
    close_handle(&write_end);
    if (!ok) host_close();
    return ok;
}

// GetConsoleScreenBufferInfo can make ConPTY insert a cursor query and
// a subsequent position update between writes, even inside a Kitty APC.
// Return zero for a split control, -1 for an ordinary escape (including ST).
static int cursor_sync(const uint8_t *s, int len)
{
    if (len < 2) return 0;
    if (s[1] != '[') return -1;
    if (!memcmp(s,"\033[6n",SDL_min(len,4))) return len < 4 ? 0 : 4;
    if (!host.awaiting_position) return -1;
    int i = 2;
    for (int field=0; field<2; ++field) {
        int start = i;
        while (i < len && i-start < 5 && s[i] >= '0' && s[i] <= '9') ++i;
        if (i == len) return 0;
        if (i == start || s[i++] != (field ? 'H' : ';')) return -1;
    }
    return i;
}

// Keep only a trailing unfinished graphics command. Move interleaved cursor
// controls just ahead of it so Ghostty can answer before ConPTY resumes.
static int ready_output(uint8_t *data, int len)
{
    uint8_t *end = data+len, *scan = data;
    while ((scan = memchr(scan,'\033',end-scan)) != NULL) {
        uint8_t *start = scan++;
        if (scan < end && *scan == '_') {
            ++scan;
            if (scan < end && *scan == 'G') {
                while (scan < end && *scan >= ' ' && *scan <= '~') ++scan;
                // The interruption can even split the two bytes of ST.
                if (end-scan >= 2 && scan[0] == '\033' && scan[1] == '\033') ++scan;
            }
        }
        if (scan == end) return (int)(start-data);
        int n = *scan == '\033' ? cursor_sync(scan,(int)(end-scan)) : -1;
        if (!n) return (int)(start-data);
        host.awaiting_position = n == 4;
        if (n > 0) {
            uint8_t control[sizeof("\033[32767;32767H")];
            memcpy(control,scan,n);
            memmove(start+n,start,scan-start);
            memcpy(start,control,n);
            scan = start+n;
        }
    }
    return len;
}

int host_read(uint8_t *data, int capacity)
{
    int len = host.held;
    if (len) memcpy(data,host.partial,len);
    host.held = 0;
    for (;;) {
        DWORD n;
        if (!ReadFile(host.output,data+len,capacity-len,&n,NULL) || !n) return len;
        len += (int)n;
        int ready = ready_output(data,len);
        if (len-ready > COUNT(host.partial) || len-ready >= capacity) return len;
        if (!ready) continue;
        host.held = len-ready;
        if (host.held) memcpy(host.partial,data+ready,host.held);
        return ready;
    }
}

bool host_write(const uint8_t *data, int count)
{
    while (count > 0) {
        DWORD n;
        if (!WriteFile(host.input, data, count, &n, NULL) || !n) return false;
        count -= (int)n;
        data += n;
    }
    return true;
}

void host_resize(GridSize size)
{
    AcquireSRWLockShared(&host.lock);
    if (host.console) ConptyResizePseudoConsole(host.console, dimensions(size));
    ReleaseSRWLockShared(&host.lock);
}

void host_stop(void)
{
    // Close the entire pseudoconsole, including any foreground TUI. Its
    // output must still be drained until the last client lets go of the pipe.
    AcquireSRWLockExclusive(&host.lock);
    HPCON console = host.console;
    host.console = NULL;
    ReleaseSRWLockExclusive(&host.lock);
    if (console) ConptyClosePseudoConsole(console);
}

void host_close(void)
{
    if (host.console) ConptyClosePseudoConsole(host.console);
    close_handle(&host.input);
    close_handle(&host.output);
}

// Limit capture to a real left-button selection in this window. Cancel it
// synchronously even if a release is lost while switching applications.
static HWND window;
static LRESULT CALLBACK window_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp,
                                    UINT_PTR id, DWORD_PTR ref)
{
    App *a = (App *)ref;
    // Captured moves can be outside the client rectangle. Use the button
    // state attached to this message rather than SDL's later global sample.
    if (msg == WM_MOUSEMOVE && (wp & MK_LBUTTON) && GetCapture() == hwnd && a->term.selecting) {
        SDL_Event move = { .type = SDL_EVENT_MOUSE_MOTION };
        move.motion.windowID = SDL_GetWindowID(a->window);
        move.motion.state = SDL_BUTTON_LMASK;
        move.motion.x = (float)(short)LOWORD(lp);
        move.motion.y = (float)(short)HIWORD(lp);
        SDL_PushEvent(&move);
        return 0;
    }
    if ((msg == WM_MOUSEMOVE && !(wp & MK_LBUTTON)) || msg == WM_LBUTTONUP ||
        msg == WM_CANCELMODE || msg == WM_KILLFOCUS ||
        (msg == WM_ACTIVATE && LOWORD(wp) == WA_INACTIVE) ||
        (msg == WM_KEYDOWN && wp == VK_ESCAPE)) {
        if (GetCapture() == hwnd) ReleaseCapture();
    }
    if (msg == WM_CAPTURECHANGED && (HWND)lp != hwnd && a->term.selecting) {
        SDL_Event cancel = { .type = SDL_EVENT_USER + 1 };
        SDL_PushEvent(&cancel);
    }
    if (msg == WM_NCDESTROY) RemoveWindowSubclass(hwnd, window_proc, id);
    return DefSubclassProc(hwnd, msg, wp, lp);
}

void host_window(App *a)
{
    window = SDL_GetPointerProperty(SDL_GetWindowProperties(a->window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, NULL);
    SetWindowSubclass(window, window_proc, 1, (DWORD_PTR)a);
}

void host_capture(bool capture)
{
    if (capture) SetCapture(window);
    else if (GetCapture() == window) ReleaseCapture();
}

static int CALLBACK add_family(const LOGFONTW *lf, const TEXTMETRICW *tm, DWORD type, LPARAM param)
{
    if ((type & TRUETYPE_FONTTYPE) && lf->lfFaceName[0] != L'@') {
        char name[FONT_NAME];
        if (WideCharToMultiByte(CP_UTF8, 0, lf->lfFaceName, -1, name, sizeof(name), NULL, NULL))
            font_add((Fonts *)param, name, !(tm->tmPitchAndFamily & TMPF_FIXED_PITCH));
    }
    return 1;
}

void system_fonts(Fonts *fonts)
{
    HDC dc = GetDC(NULL);
    LOGFONTW query = { .lfCharSet = DEFAULT_CHARSET };
    EnumFontFamiliesExW(dc, &query, add_family, (LPARAM)fonts, 0);
    ReleaseDC(NULL, dc);
}

Face system_face(const char *name, float size, int style, bool ligatures)
{
    wchar_t family[LF_FACESIZE];
    Face result = {0};
    if (!MultiByteToWideChar(CP_UTF8, 0, name, -1, family, COUNT(family))) return result;
    HDC dc = CreateCompatibleDC(NULL);
    HFONT font = CreateFontW(-(int)size, 0, 0, 0, style & 1 ? FW_BOLD : FW_NORMAL, style & 2,
                             FALSE, FALSE, DEFAULT_CHARSET, OUT_TT_ONLY_PRECIS, CLIP_DEFAULT_PRECIS,
                             DEFAULT_QUALITY, DEFAULT_PITCH, family);
    HGDIOBJ old = SelectObject(dc, font);
    DWORD size_bytes = GetFontData(dc, 0, 0, NULL, 0);
    if (size_bytes && size_bytes != GDI_ERROR) {
        void *data = SDL_malloc(size_bytes);
        if (data && GetFontData(dc, 0, 0, data, size_bytes) == size_bytes)
            result = font_memory(data,size_bytes,size,0,ligatures);
        else SDL_free(data);
    }
    SelectObject(dc, old);
    DeleteObject(font);
    DeleteDC(dc);
    return result;
}

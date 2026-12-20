#ifdef __linux__
#define _GNU_SOURCE
#include <sys/eventfd.h>
#include <sys/syscall.h>
#endif
#include "torden.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __APPLE__
#include <util.h>
#else
#include <pty.h>
#endif

static pid_t child;
static int master = -1;
static SDL_AtomicInt stopping;
static SDL_Thread *scanner;
static Shells extra;

#ifdef __linux__
// SDL wakes an X11 wait by sending a message through the X server. A local
// eventfd lets the PTY signal the same thread without that round trip.
static int display_fd = -1, notify_fd = -1;

void host_window(App *a)
{
    void *display = SDL_GetPointerProperty(SDL_GetWindowProperties(a->window),
                                           SDL_PROP_WINDOW_X11_DISPLAY_POINTER,NULL);
    if (!display) return;
    // X11 is optional. SDL still owns the connection and processes every event.
    SDL_SharedObject *x11 = SDL_LoadObject("libX11.so.6");
    if (!x11) return;
    struct _XDisplay;
    typedef int (*ConnectionNumberFn)(struct _XDisplay *);
    ConnectionNumberFn connection = (ConnectionNumberFn)SDL_LoadFunction(x11,"XConnectionNumber");
    if (connection) display_fd = connection(display);
    SDL_UnloadObject(x11);
    if (display_fd >= 0) notify_fd = eventfd(0,EFD_CLOEXEC | EFD_NONBLOCK);
}

bool host_notify(void)
{
    if (notify_fd < 0) return false;
    int result;
    do { result = eventfd_write(notify_fd,1); } while (result < 0 && errno == EINTR);
    return result == 0 || errno == EAGAIN;
}

bool host_wait(SDL_Event *event, int timeout)
{
    if (notify_fd < 0) return SDL_WaitEventTimeout(event,timeout);
    if (SDL_PollEvent(event)) return true;
    struct pollfd fds[] = {{display_fd,POLLIN,0},{notify_fd,POLLIN,0}};
    if (poll(fds,COUNT(fds),timeout) > 0 && fds[1].revents) {
        eventfd_t count;
        if (eventfd_read(notify_fd,&count) < 0) return SDL_PollEvent(event);
        *event = (SDL_Event){ .type = SDL_EVENT_USER };
        return true;
    }
    return SDL_PollEvent(event);
}
#else
void host_window(App *a) { (void)a; }
#endif

static struct winsize winsize(GridSize size)
{
    return (struct winsize){ .ws_col = size.cols, .ws_row = size.rows,
        .ws_xpixel = size.width, .ws_ypixel = size.height };
}

static void add_executable(Shells *shells, const char *path)
{
    if (!path || path[0] != '/') return;
    const char *base = strrchr(path,'/')+1;
    if (!*base || !strcmp(base,"false") || !strcmp(base,"nologin") ||
        !strcmp(base,"tmux") || !strcmp(base,"screen")) return;
    struct stat st;
    if (stat(path,&st) || !S_ISREG(st.st_mode) || access(path,X_OK)) return;
    char name[NAME_MAX+1];
    SDL_strlcpy(name,base,sizeof(name));
    name[0] = (char)SDL_toupper((unsigned char)name[0]);
    shell_add(shells,name,path,NULL);
}

void system_shells(Shells *shells)
{
    // Auto uses the first valid entry: $SHELL, login shell, then a system shell.
    const char *preferred = getenv("SHELL");
    add_executable(shells,preferred);
    const struct passwd *pw = getpwuid(getuid());
    if (pw) add_executable(shells,pw->pw_shell);
#ifdef __APPLE__
    add_executable(shells,"/bin/zsh");
#endif
    add_executable(shells,"/bin/sh");
    setusershell();
    const char *entry;
    while ((entry = getusershell())) add_executable(shells,entry);
    endusershell();

    // Resolve a bare $SHELL at launch, but do not probe every PATH directory
    // for unrelated executables (especially slow on network and WSL mounts).
    if (preferred && *preferred && !strchr(preferred,'/')) {
        path_shells(shells,preferred);
        for (int i=0; i<shells->count; ++i)
            if (!SDL_strcasecmp(preferred,shells->items[i].name)) shells->automatic = i;
    }
}

// A newly installed shell may be on PATH before /etc/shells is updated.
void path_shells(Shells *shells, const char *wanted)
{
    static const char *names[] = {"bash","zsh","fish","dash","ksh","tcsh","nu","pwsh"};
    unsigned missing = 0;
    for (int i=0; i<COUNT(names); ++i) {
        if (wanted && SDL_strcasecmp(wanted,names[i])) continue;
        missing |= 1u<<i;
        for (int j=0; j<shells->count; ++j)
            if (!SDL_strcasecmp(names[i],shells->items[j].name)) missing &= ~(1u<<i);
    }
    if (!missing) return;
    const char *path = getenv("PATH");
#ifdef __APPLE__
    // Finder's PATH normally omits both Homebrew prefixes.
    char *dirs = NULL;
    SDL_asprintf(&dirs,"%s:/opt/homebrew/bin:/usr/local/bin",path ? path : "");
#else
    char *dirs = path ? SDL_strdup(path) : NULL;
#endif
    char *save = NULL;
    for (char *dir = dirs ? strtok_r(dirs,":",&save) : NULL; dir && missing; dir = strtok_r(NULL,":",&save)) {
        if (*dir != '/') continue;
        for (int i=0; i<COUNT(names); ++i) {
            if (SDL_GetAtomicInt(&stopping)) break;
            if (!(missing & (1u<<i))) continue;
            char file[PATH_MAX];
            int before = shells->count;
            if (SDL_snprintf(file,sizeof(file),"%s/%s",dir,names[i]) < (int)sizeof(file))
                add_executable(shells,file);
            if (shells->count != before) missing &= ~(1u<<i);
        }
    }
    SDL_free(dirs);
}

static int SDLCALL scan_path(void *unused)
{
    (void)unused;
    path_shells(&extra,NULL);
    SDL_Event event = { .type = SDL_EVENT_USER+2 };
    SDL_PushEvent(&event);
#ifdef __linux__
    host_notify();
#endif
    return 0;
}

// Publish on the event thread, appending only, so open dropdown indices
// and the active shell remain stable while the scan completes.
void scan_shells(Shells *shells)
{
    static bool started;
    if (started) return;
    started = true;
    scanner = SDL_CreateThread(scan_path,"Torden shells",NULL);
    if (!scanner) path_shells(shells,NULL);
}

void collect_shells(Shells *shells)
{
    if (!scanner) return;
    SDL_WaitThread(scanner,NULL);
    scanner = NULL;
    if (shells) {
        for (int i=0; i<extra.count; ++i)
            shell_add(shells,extra.items[i].name,extra.items[i].path,NULL);
    }
    shells_destroy(&extra);
}

bool host_open(GridSize size, const Shell *shell, const char *directory)
{
    setenv("SHELL",shell->path,1);
    const char *argv0 = shell->path;
#ifdef __APPLE__
    // macOS GUI apps don't inherit an interactive shell's PATH. Start a
    // login shell so /etc/zprofile and the user's profile run as usual.
    if (!getenv("LANG") && !getenv("LC_ALL")) setenv("LC_CTYPE","UTF-8",0);
    char login[NAME_MAX+2];
    SDL_snprintf(login,sizeof(login),"-%s",strrchr(shell->path,'/')+1);
    argv0 = login;
#endif
    const char *home = getenv("HOME");
    struct winsize ws = winsize(size);
    int fd_limit = getdtablesize();
    child = forkpty(&master, NULL, NULL, &ws);
    if (child < 0) return SDL_SetError("forkpty: %s", strerror(errno));
    if (!child) {
        // Only the three PTY handles belong to the new shell. In particular,
        // don't pass on sockets and files inherited from Torden's launcher.
#ifdef SYS_close_range
        if (syscall(SYS_close_range,3u,~0u,0) < 0)
#endif
            for (int fd=3; fd<fd_limit; ++fd) close(fd);
        signal(SIGPIPE,SIG_DFL);
        if (directory) {
            if (chdir(directory) < 0) _exit(1);
        } else if (home && chdir(home) < 0) chdir("/");
        execl(shell->path, argv0, (char *)NULL);
        _exit(127);
    }
    if (fcntl(master,F_SETFD,FD_CLOEXEC) < 0 || fcntl(master,F_SETFL,O_NONBLOCK) < 0) {
        SDL_SetError("Cannot make PTY nonblocking: %s",strerror(errno));
        host_close();
        return false;
    }
    return true;
}

int host_try_write(const uint8_t *data, int count)
{
    ssize_t n = write(master,data,count);
    return n > 0 ? (int)n : 0;
}

int host_read(uint8_t *data, int capacity)
{
    struct pollfd fd = { .fd = master, .events = POLLIN };
    while (!SDL_GetAtomicInt(&stopping)) {
        // Drain a burst without a separate readiness check for each chunk.
        ssize_t n = read(master, data, capacity);
        if (n >= 0 || (errno != EINTR && errno != EAGAIN)) return (int)n;
        if (errno == EAGAIN && poll(&fd, 1, 100) < 0 && errno != EINTR) break;
    }
    return 0;
}

bool host_write(const uint8_t *data, int count)
{
    struct pollfd fd = { .fd = master, .events = POLLOUT };
    while (count > 0 && !SDL_GetAtomicInt(&stopping)) {
        ssize_t n = write(master, data, count);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && errno == EAGAIN) { poll(&fd, 1, 100); continue; }
        if (n <= 0) return false;
        count -= (int)n;
        data += n;
    }
    return true;
}

void host_resize(GridSize size)
{
    struct winsize ws = winsize(size);
    ioctl(master, TIOCSWINSZ, &ws);
}

void host_stop(void)
{
    SDL_SetAtomicInt(&stopping, 1);
    kill(child, SIGHUP);
    collect_shells(NULL);
}

void host_close(void)
{
#ifdef __linux__
    if (notify_fd >= 0) close(notify_fd);
    notify_fd = -1;
#endif
    close(master);
    int rc;
    do { rc = waitpid(child,NULL,WNOHANG); } while (rc < 0 && errno == EINTR);
    if (rc == 0) {
        kill(child, SIGKILL);
        while (waitpid(child,NULL,0) < 0 && errno == EINTR) {}
    }
}

void host_capture(bool capture) { SDL_CaptureMouse(capture); }

#ifdef __linux__
#define _GNU_SOURCE
#include <sys/syscall.h>
#endif
#include "torden.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <pthread.h>
#include <stdatomic.h>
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
static atomic_bool stopping, scanned;
static pthread_t scanner;
static bool scanning;
static Shells extra;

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
    snprintf(name,sizeof(name),"%s",base);
    name[0] = (char)toupper((unsigned char)name[0]);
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
            if (!strcasecmp(preferred,shells->items[i].name)) shells->automatic = i;
    }
}

// A newly installed shell may be on PATH before /etc/shells is updated.
void path_shells(Shells *shells, const char *wanted)
{
    static const char *names[] = {"bash","zsh","fish","dash","ksh","tcsh","nu","pwsh"};
    unsigned missing = 0;
    for (int i=0; i<COUNT(names); ++i) {
        if (wanted && strcasecmp(wanted,names[i])) continue;
        missing |= 1u<<i;
        for (int j=0; j<shells->count; ++j)
            if (!strcasecmp(names[i],shells->items[j].name)) missing &= ~(1u<<i);
    }
    if (!missing) return;
    const char *path = getenv("PATH");
#ifdef __APPLE__
    // Finder's PATH normally omits both Homebrew prefixes.
    char *dirs = NULL;
    asprintf(&dirs,"%s:/opt/homebrew/bin:/usr/local/bin",path ? path : "");
#else
    char *dirs = path ? strdup(path) : NULL;
#endif
    char *save = NULL;
    for (char *dir = dirs ? strtok_r(dirs,":",&save) : NULL; dir && missing; dir = strtok_r(NULL,":",&save)) {
        if (*dir != '/') continue;
        for (int i=0; i<COUNT(names); ++i) {
            if (stopping) break;
            if (!(missing & (1u<<i))) continue;
            char file[PATH_MAX];
            int before = shells->count;
            if (snprintf(file,sizeof(file),"%s/%s",dir,names[i]) < (int)sizeof(file))
                add_executable(shells,file);
            if (shells->count != before) missing &= ~(1u<<i);
        }
    }
    free(dirs);
}

static void *scan_path(void *events)
{
    path_shells(&extra,NULL);
    scanned = true;
    fj_wake(events);
    return NULL;
}

// Publish on the event thread, appending only, so open dropdown indices
// and the active shell remain stable while the scan completes.
void scan_shells(App *a)
{
    static bool started;
    if (started) return;
    started = true;
    scanning = pthread_create(&scanner,NULL,scan_path,a->events) == 0;
    if (!scanning) path_shells(&a->shells,NULL);
}

void collect_shells(Shells *shells)
{
    if (!scanning || (shells && !scanned)) return;
    pthread_join(scanner,NULL);
    scanning = false;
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
    snprintf(login,sizeof(login),"-%s",strrchr(shell->path,'/')+1);
    argv0 = login;
#endif
    const char *home = getenv("HOME");
    struct winsize ws = winsize(size);
    int fd_limit = getdtablesize();
    child = forkpty(&master, NULL, NULL, &ws);
    if (child < 0) return app_error("forkpty: %s", strerror(errno));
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
        app_error("Cannot make PTY nonblocking: %s",strerror(errno));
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
    while (!stopping) {
        // Drain a burst without a separate readiness check for each chunk.
        ssize_t n = read(master, data, capacity);
#ifdef __linux__
        // A redraw can arrive in two pieces. On waking up, take one more
        // nonblocking read before notifying the UI. Short echoes and an
        // already flowing stream stay on the single-read path.
        if ((fd.revents & POLLIN) && n >= 1024 && n < capacity) {
            ssize_t more = read(master, data+n, capacity-n);
            if (more > 0) n += more;
        }
#endif
        if (n >= 0 || (errno != EINTR && errno != EAGAIN)) return (int)n;
        if (errno == EAGAIN && poll(&fd, 1, 100) < 0 && errno != EINTR) break;
    }
    return 0;
}

bool host_write(const uint8_t *data, int count)
{
    struct pollfd fd = { .fd = master, .events = POLLOUT };
    while (count > 0 && !stopping) {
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
    stopping = true;
    kill(child, SIGHUP);
    collect_shells(NULL);
}

void host_close(void)
{
    close(master);
    int rc;
    do { rc = waitpid(child,NULL,WNOHANG); } while (rc < 0 && errno == EINTR);
    if (rc == 0) {
        kill(child, SIGKILL);
        while (waitpid(child,NULL,0) < 0 && errno == EINTR) {}
    }
}

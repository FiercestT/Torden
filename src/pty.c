#include "torden.h"

#define OUTPUT_LIMIT (1024 * 1024)
#define INPUT_LIMIT (MAX_PASTE + 256u * 1024)
#define REPLY_LIMIT (64u * 1024)

// Only the event thread touches Ghostty or the renderer. Blocking PTY calls
// run on separate threads; the reader sleeps when the output queue is full.
typedef struct Packet {
    struct Packet *next;
    GridSize resize;
    int len;
    uint8_t data[];
} Packet;

typedef struct {
    Packet *head, *tail;
    size_t bytes;
} Queue;

static struct {
    Queue in, out;
    SDL_Mutex *lock;
    SDL_Condition *changed;
    SDL_Thread *reader, *writer;
    bool stopping, done, notified, writing, input_closed;
} io;

static void wake(void)
{
#ifdef __linux__
    if (host_notify()) return;
#endif
    SDL_Event e = { .type = SDL_EVENT_USER };
    SDL_PushEvent(&e);
}

static bool push(Queue *q, const void *data, int len, GridSize size)
{
    Packet *p = SDL_malloc(sizeof(Packet) + len);
    if (!p) return false;
    *p = (Packet){ .len = len, .resize = size };
    if (len) memcpy(p->data, data, len);
    if (q->tail) q->tail->next = p;
    else q->head = p;
    q->tail = p;
    q->bytes += sizeof(Packet) + len;
    return true;
}

static Packet *pop(Queue *q)
{
    Packet *p = q->head;
    if (!p) return NULL;
    q->head = p->next;
    if (!q->head) q->tail = NULL;
    q->bytes -= sizeof(Packet) + p->len;
    return p;
}

static int SDLCALL read_output(void *unused)
{
    (void)unused;
    uint8_t data[32768];
    int n;
    while ((n = host_read(data, sizeof(data))) > 0) {
        SDL_LockMutex(io.lock);
        while (!io.stopping && io.out.bytes >= OUTPUT_LIMIT)
            SDL_WaitCondition(io.changed, io.lock);
        // A single wakeup covers the entire drain, including packets
        // received while the event thread is parsing the previous one.
        bool notify = !io.notified && !io.stopping;
        io.notified = true;
        // Drain even during close: closing ConPTY may wait for the pipe.
        if (!io.stopping && !push(&io.out, data, n, (GridSize){0})) {
            // A dropped fragment could change how the next escape is parsed.
            io.done = io.stopping = true;
            notify = true;
            SDL_BroadcastCondition(io.changed);
        }
        SDL_UnlockMutex(io.lock);
        if (notify) wake();
    }
    SDL_LockMutex(io.lock);
    io.done = true;
    SDL_UnlockMutex(io.lock);
    wake();
    return 0;
}

static int SDLCALL write_input(void *unused)
{
    (void)unused;
    for (;;) {
        SDL_LockMutex(io.lock);
        io.writing = false;
        while (!io.stopping && !io.in.head) SDL_WaitCondition(io.changed, io.lock);
        Packet *p = io.stopping ? NULL : pop(&io.in);
        io.writing = p != NULL;
        SDL_UnlockMutex(io.lock);
        if (!p) break;
        bool ok = true;
        if (p->len) ok = host_write(p->data, p->len);
        else host_resize(p->resize);
        SDL_free(p);
        if (!ok) {
            SDL_LockMutex(io.lock);
            io.input_closed = true;
            SDL_UnlockMutex(io.lock);
            break;
        }
    }
    return 0;
}

// Called with io.lock held. Only the first queued packet needs to wake an
// idle writer; a writer already handling a packet will check the queue next.
static bool queue_input(const void *data, int len, GridSize size)
{
    bool idle = !io.in.head && !io.writing;
    if (!push(&io.in,data,len,size)) return false;
    if (idle) SDL_BroadcastCondition(io.changed);
    return true;
}

static bool send_input(const void *data, size_t len, size_t limit)
{
    if (!io.lock || !len || len > limit-sizeof(Packet)) return false;
    SDL_LockMutex(io.lock);
    if (io.stopping || io.input_closed || io.in.bytes > limit-sizeof(Packet)-len) {
        SDL_UnlockMutex(io.lock);
        return false;
    }
#ifndef _WIN32
    // A nonblocking PTY can usually take the whole key immediately. Never
    // overtake a pending resize, paste or the writer's in-flight packet.
    if (len <= 256 && !io.writing && !io.in.head) {
        int n = host_try_write(data,(int)len);
        data = (const uint8_t *)data+n;
        len -= n;
    }
#endif
    bool ok = !len || queue_input(data,(int)len,(GridSize){0});
    SDL_UnlockMutex(io.lock);
    return ok;
}

bool pty_send(const void *data, size_t len)
{
    return send_input(data,len,INPUT_LIMIT);
}

// A program can request replies indefinitely without reading them. Don't
// block the event loop or let those replies crowd out typing and pastes.
void pty_reply(const void *data, size_t len)
{
    send_input(data,len,REPLY_LIMIT);
}

void pty_resize(GridSize size)
{
    if (!io.lock) return;
    SDL_LockMutex(io.lock);
    if (!io.stopping && !io.input_closed) {
        if (io.in.tail && !io.in.tail->len) io.in.tail->resize = size;
        else queue_input(NULL,0,size);
    }
    SDL_UnlockMutex(io.lock);
}

// Yield to input every 2 ms. A burst can briefly empty the queue between
// writes, so signal bulk output by volume as well as by time.
bool pty_drain(App *a)
{
    Uint64 start = SDL_GetTicksNS();
    size_t bytes = 0;
    do {
        SDL_LockMutex(io.lock);
        bool full = io.out.bytes >= OUTPUT_LIMIT;
        Packet *p = pop(&io.out);
        bool ended = !p && io.done;
        if (!p) io.notified = false;
        if (full && io.out.bytes < OUTPUT_LIMIT) SDL_BroadcastCondition(io.changed);
        SDL_UnlockMutex(io.lock);
        if (ended) a->running = false;
        if (!p) return bytes >= 8192;
        ghostty_terminal_vt_write(a->term.vt, p->data, p->len);
        bytes += p->len;
        SDL_free(p);
        a->dirty = true;
    } while (SDL_GetTicksNS()-start < SDL_MS_TO_NS(2));
    wake();
    return true;
}

// The first usable shell is the platform default. Keep duplicate entries
// (e.g. /bin/bash and /usr/bin/bash) out of the picker.
void shell_add(Shells *shells, const char *name, const char *path, const char *args)
{
    if (!name || !*name || !path || !*path) return;
    for (int i=0; i<shells->count; ++i)
        if (!SDL_strcasecmp(shells->items[i].name,name)) return;
    Shell *items = SDL_realloc(shells->items,(shells->count+1)*sizeof(Shell));
    if (!items) return;
    shells->items = items;
    Shell shell = {SDL_strdup(name),SDL_strdup(path),args};
    if (!shell.name || !shell.path) {
        SDL_free(shell.name);
        SDL_free(shell.path);
        return;
    }
    items[shells->count++] = shell;
}

void shells_destroy(Shells *shells)
{
    for (int i=0; i<shells->count; ++i) {
        SDL_free(shells->items[i].name);
        SDL_free(shells->items[i].path);
    }
    SDL_free(shells->items);
}

bool pty_open(GridSize size, const Shell *shell, const char *directory)
{
    SDL_setenv_unsafe("TERM", "xterm-256color", 1);
    SDL_setenv_unsafe("COLORTERM", "truecolor", 1);
    SDL_setenv_unsafe("TERM_PROGRAM", "Torden", 1);
    SDL_setenv_unsafe("TERM_PROGRAM_VERSION", TORDEN_VERSION, 1);
    io.lock = SDL_CreateMutex();
    io.changed = SDL_CreateCondition();
    if (!io.lock || !io.changed || !host_open(size,shell,directory)) {
        SDL_DestroyCondition(io.changed);
        SDL_DestroyMutex(io.lock);
        io.lock = NULL;
        return false;
    }
    io.reader = SDL_CreateThread(read_output, "Torden output", NULL);
    io.writer = SDL_CreateThread(write_input, "Torden input", NULL);
    if (io.reader && io.writer) return true;
    pty_close();
    return SDL_SetError("Cannot start terminal I/O threads.");
}

void pty_close(void)
{
    SDL_LockMutex(io.lock);
    io.stopping = true;
    SDL_BroadcastCondition(io.changed);
    SDL_UnlockMutex(io.lock);
    host_stop();
    if (io.writer) SDL_WaitThread(io.writer, NULL);
    if (io.reader) SDL_WaitThread(io.reader, NULL);
    host_close();
    while (io.in.head) SDL_free(pop(&io.in));
    while (io.out.head) SDL_free(pop(&io.out));
    SDL_DestroyCondition(io.changed);
    SDL_DestroyMutex(io.lock);
    io.lock = NULL;
}

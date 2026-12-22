#include "torden.h"
#ifdef _WIN32
#include <windows.h>
#include <process.h>
typedef HANDLE Thread;
#define WORKER unsigned __stdcall
static SRWLOCK mutex = SRWLOCK_INIT;
static CONDITION_VARIABLE changed = CONDITION_VARIABLE_INIT;
static void lock(void) { AcquireSRWLockExclusive(&mutex); }
static void unlock(void) { ReleaseSRWLockExclusive(&mutex); }
static void wait_for_io(void) { SleepConditionVariableSRW(&changed,&mutex,INFINITE,0); }
static void notify(void) { WakeAllConditionVariable(&changed); }
static bool launch(Thread *t, unsigned (__stdcall *fn)(void *))
{
    *t = (HANDLE)_beginthreadex(NULL,0,fn,NULL,0,NULL);
    return *t != NULL;
}
static void join(Thread t) { WaitForSingleObject(t,INFINITE); CloseHandle(t); }
#else
#include <pthread.h>
typedef pthread_t Thread;
#define WORKER void *
static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
static void lock(void) { pthread_mutex_lock(&mutex); }
static void unlock(void) { pthread_mutex_unlock(&mutex); }
static void wait_for_io(void) { pthread_cond_wait(&changed,&mutex); }
static void notify(void) { pthread_cond_broadcast(&changed); }
static bool launch(Thread *t, void *(*fn)(void *)) { return pthread_create(t,NULL,fn,NULL)==0; }
static void join(Thread t) { pthread_join(t,NULL); }
#endif

#ifdef __linux__
// Bound the backlog ahead of an input echo to about four full reads.
#define OUTPUT_LIMIT (128 * 1024)
#else
#define OUTPUT_LIMIT (1024 * 1024)
#endif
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
    fj_app *events;
    Thread reader, writer;
    bool reading, sending;
    bool stopping, done, notified, writing, input_closed;
} io;

static void wake(void)
{
    fj_wake(io.events);
}

static bool push(Queue *q, const void *data, int len, GridSize size)
{
    Packet *p = malloc(sizeof(Packet) + len);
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

static WORKER read_output(void *unused)
{
    (void)unused;
    uint8_t data[32768];
    int n;
    while ((n = host_read(data, sizeof(data))) > 0) {
        lock();
        while (!io.stopping && io.out.bytes >= OUTPUT_LIMIT)
            wait_for_io();
        // A single wakeup covers the entire drain, including packets
        // received while the event thread is parsing the previous one.
        bool signal = !io.notified && !io.stopping;
        io.notified = true;
        // Drain even during close: closing ConPTY may wait for the pipe.
        if (!io.stopping && !push(&io.out, data, n, (GridSize){0})) {
            // A dropped fragment could change how the next escape is parsed.
            io.done = io.stopping = true;
            signal = true;
            notify();
        }
        unlock();
        if (signal) wake();
    }
    lock();
    io.done = true;
    unlock();
    wake();
    return 0;
}

static WORKER write_input(void *unused)
{
    (void)unused;
    for (;;) {
        lock();
        io.writing = false;
        while (!io.stopping && !io.in.head) wait_for_io();
        Packet *p = io.stopping ? NULL : pop(&io.in);
        io.writing = p != NULL;
        unlock();
        if (!p) break;
        bool ok = true;
        if (p->len) ok = host_write(p->data, p->len);
        else host_resize(p->resize);
        free(p);
        if (!ok) {
            lock();
            io.input_closed = true;
            unlock();
            break;
        }
    }
    return 0;
}

// Called with the mutex held. Only the first queued packet needs to wake an
// idle writer; a writer already handling a packet will check the queue next.
static bool queue_input(const void *data, int len, GridSize size)
{
    bool idle = !io.in.head && !io.writing;
    if (!push(&io.in,data,len,size)) return false;
    if (idle) notify();
    return true;
}

static bool send_input(const void *data, size_t len, size_t limit)
{
    if (!io.events || !len || len > limit-sizeof(Packet)) return false;
    lock();
    if (io.stopping || io.input_closed || io.in.bytes > limit-sizeof(Packet)-len) {
        unlock();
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
    unlock();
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
    if (!io.events) return;
    lock();
    if (!io.stopping && !io.input_closed) {
        if (io.in.tail && !io.in.tail->len) io.in.tail->resize = size;
        else queue_input(NULL,0,size);
    }
    unlock();
}

// Yield to input every 2 ms. Once a bulk frame is pending, short writes
// belong to the same burst until a drain finds no data or we present it.
bool pty_drain(App *a, bool pending_bulk)
{
    uint64_t start = fj_time_ns();
    size_t bytes = 0;
    do {
        lock();
        bool full = io.out.bytes >= OUTPUT_LIMIT;
        Packet *p = pop(&io.out);
        bool ended = !p && io.done;
        if (!p) io.notified = false;
        if (full && io.out.bytes < OUTPUT_LIMIT) notify();
        unlock();
        if (ended) a->running = false;
        if (!p) return bytes >= 8192 || (pending_bulk && bytes != 0);
        ghostty_terminal_vt_write(a->term.vt, p->data, p->len);
        bytes += p->len;
        free(p);
        a->dirty = true;
    } while (fj_time_ns()-start < 2000000);
    wake();
    return true;
}

// The first usable shell is the platform default. Keep duplicate entries
// (e.g. /bin/bash and /usr/bin/bash) out of the picker.
void shell_add(Shells *shells, const char *name, const char *path, const char *args)
{
    if (!name || !*name || !path || !*path) return;
    for (int i=0; i<shells->count; ++i)
        if (!strcasecmp(shells->items[i].name,name)) return;
    Shell *items = realloc(shells->items,(shells->count+1)*sizeof(Shell));
    if (!items) return;
    shells->items = items;
    Shell shell = {strdup(name),strdup(path),args};
    if (!shell.name || !shell.path) {
        free(shell.name);
        free(shell.path);
        return;
    }
    items[shells->count++] = shell;
}

void shells_destroy(Shells *shells)
{
    for (int i=0; i<shells->count; ++i) {
        free(shells->items[i].name);
        free(shells->items[i].path);
    }
    free(shells->items);
}

bool pty_open(fj_app *events, GridSize size, const Shell *shell, const char *directory)
{
#ifdef _WIN32
    _putenv_s("TERM","xterm-256color");
    _putenv_s("COLORTERM","truecolor");
    _putenv_s("TERM_PROGRAM","Torden");
    _putenv_s("TERM_PROGRAM_VERSION",TORDEN_VERSION);
#else
    setenv("TERM","xterm-256color",1);
    setenv("COLORTERM","truecolor",1);
    setenv("TERM_PROGRAM","Torden",1);
    setenv("TERM_PROGRAM_VERSION",TORDEN_VERSION,1);
#endif
    if (!host_open(size,shell,directory)) return false;
    io.events = events;
    io.reading = launch(&io.reader,read_output);
    io.sending = io.reading && launch(&io.writer,write_input);
    if (io.reading && io.sending) return true;
    pty_close();
    return app_error("Cannot start terminal I/O threads.");
}

void pty_close(void)
{
    if (!io.events) return;
    lock();
    io.stopping = true;
    notify();
    unlock();
    host_stop();
    if (io.sending) join(io.writer);
    if (io.reading) join(io.reader);
    host_close();
    while (io.in.head) free(pop(&io.in));
    while (io.out.head) free(pop(&io.out));
    io.events = NULL;
}

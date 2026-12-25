/**
 * @file mhost_k_win.c
 * @brief mhost.h's readiness set on Windows, over the CRT descriptors the layer holds there. Windows has no readiness
 * queue for them, so the set polls: a wait sleeps on its wake event and the handles of watched processes, waking every
 * 10 ms while descriptors are watched to compare each one's state with the last it reported (a change to ready, or more
 * bytes, is an edge). A file on disk reads its size less its position and always takes writes; an anonymous pipe
 * reads the bytes PeekNamedPipe sees and EOF when the other end is gone, and takes writes as an empty pipe of xnu's
 * 16 KiB would, since Windows does not say how full a pipe is; a console reads its pending input. EVFILT_VNODE has no
 * descriptor-based source here and attaches without ever firing.
 */
#if defined(_WIN32)

#include "mac_priv.h"
#include "mhost.h"

#include <io.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

enum {
    D_ESRCH = 3,
    D_ENOMEM = 12,
    D_EINVAL = 22,
    D_PIPE_SIZE = 16384,
    D_PIPE_BUF = 512,
    POLL_MS = 10,
    MAX_PROCS = 62,
};

#define D_NOTE_EXIT 0x80000000u

typedef struct watch {
    uint64_t key;
    int kind;
    int fd;
    HANDLE proc;
    bool done;
    bool ready;
    int64_t data;
} watch;

struct mh_kset {
    SRWLOCK lock;
    HANDLE wake;
    watch *w;
    size_t n, cap;
};

typedef struct start {
    void (*fn)(void *);
    void *arg;
} start;

static DWORD WINAPI thread_main(LPVOID p)
{
    start s = *(start *)p;
    free(p);
    s.fn(s.arg);
    return 0;
}

int64_t mh_kthread(void (*fn)(void *), void *arg)
{
    start *s = malloc(sizeof *s);
    if (!s)
        return -D_ENOMEM;
    s->fn = fn;
    s->arg = arg;
    HANDLE t = CreateThread(NULL, 0, thread_main, s, 0, NULL);
    if (!t) {
        free(s);
        return -D_ENOMEM;
    }
    CloseHandle(t);
    return 0;
}

mh_kset *mh_kset_new(void)
{
    mh_kset *s = calloc(1, sizeof *s);
    if (!s)
        return NULL;
    InitializeSRWLock(&s->lock);
    s->wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!s->wake) {
        free(s);
        return NULL;
    }
    return s;
}

void mh_kset_free(mh_kset *s)
{
    if (!s)
        return;
    for (size_t i = 0; i < s->n; i++)
        if (s->w[i].proc)
            CloseHandle(s->w[i].proc);
    CloseHandle(s->wake);
    free(s->w);
    free(s);
}

static int64_t state(int fd, int kind, int64_t lowat, mh_kstate *out)
{
    out->ready = out->eof = false;
    out->error = 0;
    out->data = 0;
    intptr_t oh = _get_osfhandle(fd);
    if (oh == -1)
        return -9;
    HANDLE h = (HANDLE)oh;
    switch (GetFileType(h)) {
    case FILE_TYPE_DISK:
        out->type = MH_KT_FILE;
        if (kind == MH_K_READ) {
            int64_t size = _filelengthi64(fd), at = _telli64(fd);
            out->data = size >= 0 && at >= 0 ? size - at : 0;
            out->ready = out->data != 0;
        } else {
            out->data = 1;
            out->ready = true;
        }
        return 0;
    case FILE_TYPE_PIPE: {
        out->type = MH_KT_PIPE;
        DWORD avail = 0;
        if (!PeekNamedPipe(h, NULL, 0, NULL, &avail, NULL)) {
            DWORD e = GetLastError();
            if (e == ERROR_BROKEN_PIPE || e == ERROR_NO_DATA || e == ERROR_PIPE_NOT_CONNECTED) {
                out->eof = out->ready = true;
                return 0;
            }
            if (kind == MH_K_READ)
                return 0;
        }
        if (kind == MH_K_READ) {
            out->data = (int64_t)avail;
            out->ready = out->data >= (lowat > 1 ? lowat : 1);
        } else {
            out->data = D_PIPE_SIZE;
            out->ready = out->data >= (lowat > D_PIPE_BUF ? lowat : D_PIPE_BUF);
        }
        return 0;
    }
    case FILE_TYPE_CHAR: {
        out->type = MH_KT_TTY;
        DWORD events = 0;
        if (kind == MH_K_READ) {
            if (!GetNumberOfConsoleInputEvents(h, &events))
                return -D_EINVAL;
            out->data = (int64_t)events;
            out->ready = events > 0;
        } else {
            DWORD mode;
            if (!GetConsoleMode(h, &mode))
                return -D_EINVAL;
            out->data = 1;
            out->ready = true;
        }
        return 0;
    }
    default:
        return -D_EINVAL;
    }
}

int64_t mh_kset_probe(mh_kset *s, int fd, int kind, int64_t lowat, mh_kstate *out)
{
    (void)s;
    return state(fd, kind, lowat, out);
}

int64_t mh_kset_add(mh_kset *s, uint64_t key, int kind, int64_t target, uint32_t fflags)
{
    (void)fflags;
    watch w = { .key = key, .kind = kind, .fd = (int)target };
    if (kind == MH_K_PROC) {
        w.fd = -1;
        w.proc = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, (DWORD)target);
        if (!w.proc)
            return -D_ESRCH;
    } else if (kind == MH_K_READ || kind == MH_K_WRITE) {
        mh_kstate st;
        int64_t rc = state((int)target, kind, 0, &st);
        if (rc != 0)
            return rc;
        w.ready = st.ready;
        w.data = st.data;
    } else {
        w.fd = -1;
    }
    AcquireSRWLockExclusive(&s->lock);
    if (s->n == s->cap) {
        size_t cap = s->cap ? s->cap * 2 : 16;
        watch *nw = realloc(s->w, cap * sizeof *nw);
        if (!nw) {
            ReleaseSRWLockExclusive(&s->lock);
            if (w.proc)
                CloseHandle(w.proc);
            return -D_ENOMEM;
        }
        s->w = nw;
        s->cap = cap;
    }
    s->w[s->n++] = w;
    ReleaseSRWLockExclusive(&s->lock);
    return 0;
}

void mh_kset_del(mh_kset *s, uint64_t key, int kind, int64_t target)
{
    (void)kind;
    (void)target;
    AcquireSRWLockExclusive(&s->lock);
    for (size_t i = 0; i < s->n; i++)
        if (s->w[i].key == key) {
            if (s->w[i].proc)
                CloseHandle(s->w[i].proc);
            s->w[i] = s->w[--s->n];
            break;
        }
    ReleaseSRWLockExclusive(&s->lock);
}

static int put(mh_kev *ev, int n, int max, uint64_t key, int kind, uint32_t fflags, int64_t data)
{
    if (n < max)
        ev[n] = (mh_kev){ .key = key, .kind = kind, .fflags = fflags, .data = data };
    return n < max ? n + 1 : n;
}

void mh_kset_wait(mh_kset *s, int64_t timeout_ns)
{
    HANDLE h[MAX_PROCS + 1];
    DWORD nh = 0;
    bool fds = false;
    h[nh++] = s->wake;
    AcquireSRWLockShared(&s->lock);
    for (size_t i = 0; i < s->n; i++) {
        if (s->w[i].proc && !s->w[i].done && nh <= MAX_PROCS)
            h[nh++] = s->w[i].proc;
        fds |= s->w[i].fd >= 0;
    }
    ReleaseSRWLockShared(&s->lock);
    DWORD ms = timeout_ns < 0 ? INFINITE : (DWORD)((timeout_ns + 999999) / 1000000);
    if (fds && ms > POLL_MS)
        ms = POLL_MS;
    WaitForMultipleObjects(nh, h, FALSE, ms);
}

int64_t mh_kset_take(mh_kset *s, mh_kev *ev, int max)
{
    int n = 0;
    AcquireSRWLockExclusive(&s->lock);
    for (size_t i = 0; i < s->n; i++) {
        watch *w = &s->w[i];
        if (w->proc && !w->done && WaitForSingleObject(w->proc, 0) == WAIT_OBJECT_0) {
            DWORD code = 0;
            GetExitCodeProcess(w->proc, &code);
            w->done = true;
            n = put(ev, n, max, w->key, MH_K_PROC, D_NOTE_EXIT, (int64_t)(code & 0xff) << 8);
        } else if (w->fd >= 0) {
            mh_kstate st;
            if (state(w->fd, w->kind, 0, &st) == 0) {
                if (st.ready && (!w->ready || st.data > w->data))
                    n = put(ev, n, max, w->key, w->kind, 0, 0);
                w->ready = st.ready;
                w->data = st.data;
            }
        }
    }
    ReleaseSRWLockExclusive(&s->lock);
    return n;
}

void mh_kset_wake(mh_kset *s, uint32_t n)
{
    (void)n;
    SetEvent(s->wake);
}

#endif

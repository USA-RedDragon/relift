/**
 * @file mhost_k_win.c
 * @brief mhost.h's readiness set on Windows, over the CRT descriptors the layer holds there. Every source ends in a
 * kernel wait that posts the set's semaphore, and mh_kset_wait waits only on that semaphore and a high-resolution
 * waitable timer, so the number of watches is not bound by WaitForMultipleObjects' 64 handles: a process handle, a
 * console input handle and the event of a ReadDirectoryChangesW read are registered thread-pool waits (the pool's
 * wait threads take 63 handles each; a console drops the input records a read skips, which would keep it signalled);
 * a pipe opened for overlapped I/O keeps a zero-byte overlapped read pending; a
 * synchronous pipe (every anonymous pipe) has a helper thread blocked in a zero-byte ReadFile, cancelled with
 * CancelSynchronousIo before the set or a probe measures that pipe, as Windows queues every other call on the pipe
 * behind it; sockets are waited by one thread in WSAPoll, which leaves a socket blocking as the guest made it
 * (WSAEventSelect would not). Windows signals a pipe, a socket or a console only when it goes from nothing to read
 * (or no room) to ready, so a source is armed while its descriptor is not ready, and a ready one is measured again
 * every 10 ms to see more arrive or its state fall back; a pipe's write end has no signal at all and is always
 * measured that way. A pipe's counts come from NtQueryInformationFile's FilePipeLocalInformation: the unread bytes,
 * the room the writer's quota has left, and EOF when the pipe is closing. A file on disk reads its size less its
 * position and always takes writes; its growth and EVFILT_VNODE come from ReadDirectoryChangesW on its directory, the
 * NOTE_* bits by comparing the file's size, link count, attributes and change and write times before and after; NTFS
 * posts a write through a handle that stays open only when that handle is flushed or closed or the file's metadata
 * next changes, so the layer's own writes and path changes also tell the sets (mhk_win_touched), whose next take looks at
 * the file at once. A socket reads FIONREAD (one pending connection for a listener) and takes writes as its SO_SNDBUF,
 * since Windows does not say how much of it is free. A process's exit code becomes xnu's wait status: an NTSTATUS
 * exception code is the signal its Unix counterpart would have been, any other code exits with its low byte.
 */
#if defined(_WIN32)

#include <winsock2.h>

#include "mac_priv.h"
#include "mhost.h"
#include "mhost_k.h"

#include <io.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

enum {
    D_SIGINT = 2,
    D_ESRCH = 3,
    D_SIGILL = 4,
    D_SIGTRAP = 5,
    D_SIGABRT = 6,
    D_SIGFPE = 8,
    D_EBADF = 9,
    D_SIGBUS = 10,
    D_SIGSEGV = 11,
    D_ENOMEM = 12,
    D_EACCES = 13,
    D_EINVAL = 22,
    D_PIPE_SIZE = 16384,
    D_PIPE_BUF = 512,
    D_NOTE_DELETE = 0x1,
    D_NOTE_WRITE = 0x2,
    D_NOTE_EXTEND = 0x4,
    D_NOTE_ATTRIB = 0x8,
    D_NOTE_LINK = 0x10,
    D_NOTE_RENAME = 0x20,
    D_NOTE_EXITSTATUS = 0x04000000,
    POLL_NS = 10000000,
    PIPE_LOCAL_INFO = 24,
    MODE_INFO = 16,
    PIPE_DISCONNECTED = 1,
    PIPE_CLOSING = 4,
    DIR_BUF = 16384,
    CONS_PEEK = 64,
};

#define D_NOTE_EXIT 0x80000000u

/** @brief Where a watch's changes come from. */
enum {
    SRC_NONE,
    SRC_HELPER,
    SRC_OVL,
    SRC_MEASURE,
    SRC_SOCK,
    SRC_CONS,
    SRC_DIR,
    SRC_PROC,
};

/** @brief The IO_STATUS_BLOCK NtQueryInformationFile fills. */
typedef struct nt_iosb {
    union {
        LONG status;
        void *pointer;
    };
    ULONG_PTR info;
} nt_iosb;

/** @brief FILE_PIPE_LOCAL_INFORMATION. */
typedef struct pipe_local {
    ULONG type, config, max_instances, instances, inbound_quota, read_available, outbound_quota, write_available, state,
        end;
} pipe_local;

typedef LONG(NTAPI *query_fn)(HANDLE, nt_iosb *, void *, ULONG, ULONG);
typedef BOOL(WINAPI *same_fn)(HANDLE, HANDLE);

/** @brief What a file's directory entry says, to tell its NOTE_* changes apart. */
typedef struct snap {
    int64_t size, written, changed;
    uint32_t attrs, links;
    bool pending;
} snap;

typedef struct watch watch;

/** @brief One watched descriptor or process: its source, the state last reported (for edges), and the source's own
 * handles. */
struct watch {
    mh_kset *s;
    uint64_t key;
    int kind;
    int src;
    uint32_t type;
    HANDLE h;
    volatile LONG fired;
    bool ready, eof, done, parked, armed, busy, need;
    int64_t data;
    HANDLE wait;
    HANDLE ev;
    OVERLAPPED ov;
    HANDLE thread, go, idle;
    volatile LONG cancel, quit, failed;
    HANDLE dir;
    DWORD *buf;
    WCHAR name[MAX_PATH];
    snap was;
};

struct mh_kset {
    SRWLOCK lock;
    HANDLE sem;
    HANDLE timer;
    volatile LONG timer_busy;
    volatile LONG polled;
    volatile LONG files;
    volatile LONG dirty;
    watch **w;
    size_t n, cap;
    SOCKET wake;
    HANDLE sock_thread;
    volatile LONG sock_quit;
    mh_kset *next;
};

static INIT_ONCE g_once = INIT_ONCE_STATIC_INIT;
static SRWLOCK g_sets_lock = SRWLOCK_INIT;
static mh_kset *g_sets;
static query_fn g_query;
static same_fn g_same;
static bool g_wsa;

static BOOL CALLBACK init_once(PINIT_ONCE once, PVOID p, PVOID *ctx)
{
    (void)once;
    (void)p;
    (void)ctx;
    HMODULE nt = GetModuleHandleW(L"ntdll.dll");
    HMODULE kb = GetModuleHandleW(L"kernelbase.dll");
    if (nt)
        g_query = (query_fn)(void (*)(void))GetProcAddress(nt, "NtQueryInformationFile");
    if (kb)
        g_same = (same_fn)(void (*)(void))GetProcAddress(kb, "CompareObjectHandles");
    WSADATA wd;
    g_wsa = WSAStartup(MAKEWORD(2, 2), &wd) == 0;
    return TRUE;
}

static void init(void) { InitOnceExecuteOnce(&g_once, init_once, NULL, NULL); }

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

/** @brief Whether a and b name the same kernel object (a shared file object queues its synchronous calls); true
 * where Windows cannot say. */
static bool same_object(HANDLE a, HANDLE b) { return a == b || !g_same || g_same(a, b); }

static bool is_socket(HANDLE h)
{
    if (!g_wsa)
        return false;
    int t = 0, l = sizeof t;
    return getsockopt((SOCKET)h, SOL_SOCKET, SO_TYPE, (char *)&t, &l) == 0;
}

/** @brief The MH_KT_* kind of handle h, 0 for one no filter takes. */
static uint32_t classify(HANDLE h)
{
    switch (GetFileType(h)) {
    case FILE_TYPE_DISK:
        return MH_KT_FILE;
    case FILE_TYPE_CHAR:
        return MH_KT_TTY;
    case FILE_TYPE_PIPE:
        return is_socket(h) ? MH_KT_SOCKET : MH_KT_PIPE;
    default:
        return 0;
    }
}

static int64_t at_least(int64_t lowat, int64_t floor) { return lowat > floor ? lowat : floor; }

static int64_t pipe_state(HANDLE h, int kind, int64_t lowat, mh_kstate *out)
{
    pipe_local pl;
    nt_iosb io;
    if (g_query && g_query(h, &io, &pl, sizeof pl, PIPE_LOCAL_INFO) >= 0) {
        out->eof = pl.state == PIPE_CLOSING || pl.state == PIPE_DISCONNECTED;
        if (kind == MH_K_READ) {
            out->data = (int64_t)pl.read_available;
            out->ready = out->eof || out->data >= at_least(lowat, 1);
        } else {
            out->data = out->eof ? 0 : (int64_t)pl.write_available;
            out->ready = out->eof || out->data >= at_least(lowat, D_PIPE_BUF);
        }
        return 0;
    }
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
        out->ready = out->data >= at_least(lowat, 1);
    } else {
        out->data = D_PIPE_SIZE;
        out->ready = out->data >= at_least(lowat, D_PIPE_BUF);
    }
    return 0;
}

static void sock_state(HANDLE h, int kind, int64_t lowat, mh_kstate *out)
{
    SOCKET s = (SOCKET)h;
    WSAPOLLFD p = { .fd = s, .events = kind == MH_K_READ ? POLLRDNORM : POLLWRNORM };
    if (WSAPoll(&p, 1, 0) < 0)
        p.revents = 0;
    out->eof = (p.revents & (POLLHUP | POLLERR)) != 0;
    if (p.revents & POLLERR) {
        int err = 0, l = sizeof err;
        if (getsockopt(s, SOL_SOCKET, SO_ERROR, (char *)&err, &l) == 0 && err > 10000 && err < 10100)
            out->error = (uint32_t)(err - 10000);
    }
    if (kind == MH_K_READ) {
        int listening = 0, l = sizeof listening;
        if (getsockopt(s, SOL_SOCKET, SO_ACCEPTCONN, (char *)&listening, &l) == 0 && listening) {
            out->data = (p.revents & POLLRDNORM) ? 1 : 0;
            out->ready = out->data > 0;
            return;
        }
        u_long n = 0;
        if (ioctlsocket(s, FIONREAD, &n) == 0)
            out->data = (int64_t)n;
        out->ready = out->eof || out->data >= at_least(lowat, 1);
    } else {
        int buf = 0, l = sizeof buf;
        bool room = (p.revents & POLLWRNORM) != 0;
        if (room && getsockopt(s, SOL_SOCKET, SO_SNDBUF, (char *)&buf, &l) == 0)
            out->data = buf > 0 ? buf : 1;
        out->ready = out->eof || (room && out->data >= at_least(lowat, 1));
    }
}

/** @brief A console's pending key presses that carry a character, the input a read would return. */
static int64_t cons_keys(HANDLE h, bool *ok)
{
    INPUT_RECORD r[CONS_PEEK];
    DWORD n = 0;
    *ok = PeekConsoleInputW(h, r, CONS_PEEK, &n) != 0;
    int64_t keys = 0;
    for (DWORD i = 0; *ok && i < n; i++)
        if (r[i].EventType == KEY_EVENT && r[i].Event.KeyEvent.bKeyDown && r[i].Event.KeyEvent.uChar.UnicodeChar)
            keys += r[i].Event.KeyEvent.wRepeatCount ? r[i].Event.KeyEvent.wRepeatCount : 1;
    return keys;
}

/** @brief Removes the records at the head of a console's input that a read skips (mouse, focus, size, key
 * releases), which would keep its handle signalled with nothing to read. */
static void cons_drop(HANDLE h)
{
    for (;;) {
        INPUT_RECORD r;
        DWORD n = 0;
        if (!PeekConsoleInputW(h, &r, 1, &n) || n == 0)
            return;
        if (r.EventType == KEY_EVENT && r.Event.KeyEvent.bKeyDown && r.Event.KeyEvent.uChar.UnicodeChar)
            return;
        if (!ReadConsoleInputW(h, &r, 1, &n))
            return;
    }
}

/** @brief The state of handle h of kind type for MH_K_READ or MH_K_WRITE, as mh_kset_probe gives it. */
static int64_t measure(HANDLE h, uint32_t type, int kind, int64_t lowat, mh_kstate *out)
{
    memset(out, 0, sizeof *out);
    out->type = type;
    switch (type) {
    case MH_KT_FILE:
        if (kind == MH_K_READ) {
            LARGE_INTEGER size, at, zero = { .QuadPart = 0 };
            if (GetFileSizeEx(h, &size) && SetFilePointerEx(h, zero, &at, FILE_CURRENT))
                out->data = size.QuadPart - at.QuadPart;
            out->ready = out->data != 0;
        } else {
            out->data = 1;
            out->ready = true;
        }
        return 0;
    case MH_KT_PIPE:
        return pipe_state(h, kind, lowat, out);
    case MH_KT_SOCKET:
        sock_state(h, kind, lowat, out);
        return 0;
    case MH_KT_TTY:
        if (kind == MH_K_READ) {
            bool ok;
            DWORD events = 0;
            if (!GetNumberOfConsoleInputEvents(h, &events))
                return -D_EINVAL;
            out->data = cons_keys(h, &ok);
            out->ready = out->data > 0;
        } else {
            DWORD mode;
            if (!GetConsoleMode(h, &mode))
                return -D_EINVAL;
            out->data = 1;
            out->ready = true;
        }
        return 0;
    default:
        return -D_EINVAL;
    }
}

static void post(watch *w)
{
    InterlockedExchange(&w->fired, 1);
    ReleaseSemaphore(w->s->sem, 1, NULL);
}

static VOID CALLBACK waited(PVOID p, BOOLEAN timed_out)
{
    (void)timed_out;
    post(p);
}

static void reg(watch *w, HANDLE h)
{
    if (!w->wait && !RegisterWaitForSingleObject(&w->wait, h, waited, w, INFINITE, WT_EXECUTEONLYONCE | WT_EXECUTEINWAITTHREAD))
        w->wait = NULL;
}

static void unreg(watch *w)
{
    if (w->wait) {
        UnregisterWaitEx(w->wait, INVALID_HANDLE_VALUE);
        w->wait = NULL;
    }
}

static DWORD WINAPI helper_main(LPVOID p)
{
    watch *w = p;
    for (;;) {
        WaitForSingleObject(w->go, INFINITE);
        if (w->quit)
            return 0;
        char b[1];
        DWORD n = 0;
        if (!w->cancel && !ReadFile(w->h, b, 0, &n, NULL)) {
            DWORD e = GetLastError();
            if (e != ERROR_BROKEN_PIPE && e != ERROR_OPERATION_ABORTED && e != ERROR_PIPE_NOT_CONNECTED)
                InterlockedExchange(&w->failed, 1);
        }
        if (!w->cancel)
            post(w);
        SetEvent(w->idle);
    }
}

/** @brief Ends a pending zero-byte read: the helper's (cancelled until it acknowledges, as CancelSynchronousIo
 * misses a read not yet in the kernel) or the overlapped one. */
static void stop(watch *w)
{
    if (!w->busy)
        return;
    if (w->src == SRC_OVL) {
        unreg(w);
        DWORD n;
        if (!HasOverlappedIoCompleted(&w->ov))
            CancelIoEx(w->h, &w->ov);
        GetOverlappedResult(w->h, &w->ov, &n, TRUE);
        w->busy = false;
        return;
    }
    InterlockedExchange(&w->cancel, 1);
    for (int i = 0; WaitForSingleObject(w->idle, 0) != WAIT_OBJECT_0; i++) {
        CancelSynchronousIo(w->thread);
        if (i < 64)
            SwitchToThread();
        else
            WaitForSingleObject(w->idle, 1);
    }
    InterlockedExchange(&w->cancel, 0);
    w->busy = false;
}

static void arm_read(watch *w)
{
    if (w->busy)
        return;
    w->busy = true;
    if (w->src == SRC_OVL) {
        char b[1];
        ResetEvent(w->ev);
        memset(&w->ov, 0, sizeof w->ov);
        w->ov.hEvent = w->ev;
        if (!ReadFile(w->h, b, 0, NULL, &w->ov) && GetLastError() != ERROR_IO_PENDING)
            SetEvent(w->ev);
        reg(w, w->ev);
        return;
    }
    ResetEvent(w->idle);
    SetEvent(w->go);
}

static void poke(mh_kset *s)
{
    if (s->wake != INVALID_SOCKET)
        send(s->wake, "w", 1, 0);
}

/** @brief Arms w's source while its descriptor is not ready, and leaves a ready one to be measured on the next
 * pass. */
static void arm(watch *w)
{
    mh_kset *s = w->s;
    w->parked = w->ready && w->src != SRC_DIR && w->src != SRC_PROC && w->src != SRC_NONE;
    if (w->parked)
        return;
    switch (w->src) {
    case SRC_HELPER:
    case SRC_OVL:
        arm_read(w);
        break;
    case SRC_SOCK:
        if (!w->armed) {
            w->armed = true;
            poke(s);
        }
        break;
    case SRC_CONS:
        unreg(w);
        reg(w, w->h);
        break;
    default:
        break;
    }
}

static DWORD WINAPI sock_main(LPVOID p)
{
    mh_kset *s = p;
    WSAPOLLFD *pf = NULL;
    uint64_t *keys = NULL;
    size_t cap = 0;
    for (;;) {
        AcquireSRWLockExclusive(&s->lock);
        if (s->sock_quit) {
            ReleaseSRWLockExclusive(&s->lock);
            break;
        }
        if (cap < s->n + 1) {
            size_t c = s->n + 16;
            WSAPOLLFD *np = realloc(pf, c * sizeof *np);
            uint64_t *nk = np ? realloc(keys, c * sizeof *nk) : NULL;
            if (np)
                pf = np;
            if (nk)
                keys = nk;
            if (np && nk)
                cap = c;
        }
        ULONG n = 0;
        if (cap) {
            pf[n++] = (WSAPOLLFD){ .fd = s->wake, .events = POLLRDNORM };
            for (size_t i = 0; i < s->n && n < cap; i++) {
                watch *w = s->w[i];
                if (w->src == SRC_SOCK && w->armed) {
                    keys[n] = w->key;
                    pf[n++] = (WSAPOLLFD){ .fd = (SOCKET)w->h, .events = w->kind == MH_K_READ ? POLLRDNORM : POLLWRNORM };
                }
            }
        }
        ReleaseSRWLockExclusive(&s->lock);
        if (!n || WSAPoll(pf, n, -1) < 0) {
            Sleep(1);
            continue;
        }
        if (pf[0].revents) {
            char b[64];
            while (recv(s->wake, b, sizeof b, 0) > 0) {
            }
        }
        AcquireSRWLockExclusive(&s->lock);
        for (ULONG k = 1; k < n; k++) {
            if (!pf[k].revents)
                continue;
            for (size_t i = 0; i < s->n; i++) {
                watch *w = s->w[i];
                if (w->key == keys[k] && w->src == SRC_SOCK && w->armed) {
                    w->armed = false;
                    post(w);
                }
            }
        }
        ReleaseSRWLockExclusive(&s->lock);
    }
    free(pf);
    free(keys);
    return 0;
}

/** @brief Starts the socket thread with its loopback wake socket; false where Windows gives neither. */
static bool sock_start(mh_kset *s)
{
    if (s->sock_thread)
        return true;
    if (!g_wsa)
        return false;
    SOCKET u = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    int al = sizeof a;
    u_long on = 1;
    if (u == INVALID_SOCKET || bind(u, (struct sockaddr *)&a, sizeof a) != 0 || getsockname(u, (struct sockaddr *)&a, &al) != 0 ||
        connect(u, (struct sockaddr *)&a, sizeof a) != 0 || ioctlsocket(u, FIONBIO, &on) != 0) {
        if (u != INVALID_SOCKET)
            closesocket(u);
        return false;
    }
    s->wake = u;
    s->sock_thread = CreateThread(NULL, 0, sock_main, s, 0, NULL);
    if (!s->sock_thread) {
        closesocket(u);
        s->wake = INVALID_SOCKET;
        return false;
    }
    return true;
}

mh_kset *mh_kset_new(void)
{
    init();
    mh_kset *s = calloc(1, sizeof *s);
    if (!s)
        return NULL;
    InitializeSRWLock(&s->lock);
    s->wake = INVALID_SOCKET;
    s->sem = CreateSemaphoreW(NULL, 0, 0x7fffffff, NULL);
    s->timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!s->timer)
        s->timer = CreateWaitableTimerExW(NULL, NULL, 0, TIMER_ALL_ACCESS);
    if (!s->sem) {
        if (s->timer)
            CloseHandle(s->timer);
        free(s);
        return NULL;
    }
    AcquireSRWLockExclusive(&g_sets_lock);
    s->next = g_sets;
    g_sets = s;
    ReleaseSRWLockExclusive(&g_sets_lock);
    return s;
}

static void drop_watch(watch *w)
{
    DWORD n;
    switch (w->src) {
    case SRC_HELPER:
        stop(w);
        InterlockedExchange(&w->quit, 1);
        SetEvent(w->go);
        WaitForSingleObject(w->thread, INFINITE);
        CloseHandle(w->thread);
        CloseHandle(w->go);
        CloseHandle(w->idle);
        break;
    case SRC_OVL:
        stop(w);
        CloseHandle(w->ev);
        break;
    case SRC_DIR:
        unreg(w);
        if (w->dir) {
            if (!HasOverlappedIoCompleted(&w->ov))
                CancelIoEx(w->dir, &w->ov);
            GetOverlappedResult(w->dir, &w->ov, &n, TRUE);
            CloseHandle(w->dir);
        }
        CloseHandle(w->ev);
        free(w->buf);
        break;
    case SRC_PROC:
    case SRC_CONS:
        unreg(w);
        break;
    case SRC_SOCK:
        w->armed = false;
        poke(w->s);
        break;
    default:
        break;
    }
    if (w->h && w->src != SRC_SOCK)
        CloseHandle(w->h);
    free(w);
}

void mh_kset_free(mh_kset *s)
{
    if (!s)
        return;
    AcquireSRWLockExclusive(&g_sets_lock);
    for (mh_kset **pp = &g_sets; *pp; pp = &(*pp)->next)
        if (*pp == s) {
            *pp = s->next;
            break;
        }
    ReleaseSRWLockExclusive(&g_sets_lock);
    AcquireSRWLockExclusive(&s->lock);
    for (size_t i = 0; i < s->n; i++)
        drop_watch(s->w[i]);
    s->n = 0;
    s->sock_quit = 1;
    poke(s);
    ReleaseSRWLockExclusive(&s->lock);
    if (s->sock_thread) {
        WaitForSingleObject(s->sock_thread, INFINITE);
        CloseHandle(s->sock_thread);
    }
    if (s->wake != INVALID_SOCKET)
        closesocket(s->wake);
    CloseHandle(s->sem);
    if (s->timer)
        CloseHandle(s->timer);
    free(s->w);
    free(s);
}

/** @brief Stops the pending helper reads on the object h names (all of them with h NULL), marking them to be
 * measured and armed again (the set's lock held). */
static void quiesce(mh_kset *s, HANDLE h)
{
    for (size_t i = 0; i < s->n; i++) {
        watch *w = s->w[i];
        if (w->src == SRC_HELPER && w->busy && (!h || same_object(w->h, h))) {
            stop(w);
            w->need = true;
        }
    }
}

static bool file_snap(HANDLE h, snap *out)
{
    FILE_BASIC_INFO b;
    FILE_STANDARD_INFO st;
    if (!GetFileInformationByHandleEx(h, FileBasicInfo, &b, sizeof b) ||
        !GetFileInformationByHandleEx(h, FileStandardInfo, &st, sizeof st))
        return false;
    out->size = st.EndOfFile.QuadPart;
    out->written = b.LastWriteTime.QuadPart;
    out->changed = b.ChangeTime.QuadPart;
    out->attrs = b.FileAttributes;
    out->links = st.NumberOfLinks;
    out->pending = st.DeletePending != 0;
    return true;
}

/** @brief Opens the directory holding w's file and starts its ReadDirectoryChangesW read; false when Windows
 * gives no directory (the watch then never fires). */
static bool dir_open(watch *w)
{
    WCHAR path[MAX_PATH + 8];
    DWORD k = GetFinalPathNameByHandleW(w->h, path, MAX_PATH, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (k == 0 || k >= MAX_PATH)
        return false;
    WCHAR *sep = wcsrchr(path, L'\\');
    if (!sep || !sep[1])
        return false;
    wcscpy(w->name, sep + 1);
    sep[1] = 0;
    HANDLE d = CreateFileW(path, FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, NULL);
    if (d == INVALID_HANDLE_VALUE)
        return false;
    if (w->dir)
        CloseHandle(w->dir);
    w->dir = d;
    return true;
}

static bool dir_read(watch *w)
{
    ResetEvent(w->ev);
    memset(&w->ov, 0, sizeof w->ov);
    w->ov.hEvent = w->ev;
    DWORD filter = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_ATTRIBUTES | FILE_NOTIFY_CHANGE_SIZE |
                   FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SECURITY | FILE_NOTIFY_CHANGE_CREATION;
    if (!ReadDirectoryChangesW(w->dir, w->buf, DIR_BUF, FALSE, filter, NULL, &w->ov, NULL))
        return false;
    unreg(w);
    reg(w, w->ev);
    return true;
}

static bool named(const watch *w, const FILE_NOTIFY_INFORMATION *p)
{
    int len = (int)(p->FileNameLength / sizeof(WCHAR));
    return CompareStringOrdinal(p->FileName, len, w->name, -1, TRUE) == CSTR_EQUAL;
}

static uint32_t snap_bits(watch *w);

/** @brief The NOTE_* bits a completed directory read means for w's file, with the read issued again. */
static uint32_t dir_event(watch *w)
{
    DWORD got = 0;
    uint32_t f = 0;
    if (GetOverlappedResult(w->dir, &w->ov, &got, FALSE) && got) {
        for (const FILE_NOTIFY_INFORMATION *p = (const FILE_NOTIFY_INFORMATION *)w->buf;;) {
            if (named(w, p)) {
                if (p->Action == FILE_ACTION_REMOVED)
                    f |= D_NOTE_DELETE;
                else if (p->Action == FILE_ACTION_RENAMED_OLD_NAME)
                    f |= D_NOTE_RENAME;
            }
            if (!p->NextEntryOffset)
                break;
            p = (const FILE_NOTIFY_INFORMATION *)((const char *)p + p->NextEntryOffset);
        }
    }
    f |= snap_bits(w);
    if ((f & D_NOTE_RENAME) && !dir_open(w)) {
        unreg(w);
        return f;
    }
    if (!dir_read(w))
        unreg(w);
    return f;
}

/** @brief The NOTE_* bits of the changes to w's file since the last look, from its size, links, attributes and
 * times. */
static uint32_t snap_bits(watch *w)
{
    uint32_t f = 0;
    snap now;
    if (file_snap(w->h, &now)) {
        if (now.size > w->was.size)
            f |= D_NOTE_WRITE | D_NOTE_EXTEND;
        else if (now.size < w->was.size || now.written != w->was.written)
            f |= D_NOTE_WRITE;
        if (now.links != w->was.links)
            f |= D_NOTE_LINK;
        if ((now.links == 0 || now.pending) && !(w->was.links == 0 || w->was.pending))
            f |= D_NOTE_DELETE;
        if (now.attrs != w->was.attrs || (now.changed != w->was.changed && now.changed != now.written))
            f |= D_NOTE_ATTRIB;
        w->was = now;
    }
    return f;
}

/** @brief NOTE_RENAME when w's file no longer has the name it was watched under, with its new directory watched
 * instead. */
static uint32_t moved(watch *w)
{
    WCHAR path[MAX_PATH + 8];
    DWORD k = GetFinalPathNameByHandleW(w->h, path, MAX_PATH, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    WCHAR *sep = k && k < MAX_PATH ? wcsrchr(path, L'\\') : NULL;
    if (!sep || CompareStringOrdinal(sep + 1, -1, w->name, -1, TRUE) == CSTR_EQUAL)
        return 0;
    if (!dir_open(w) || !dir_read(w))
        unreg(w);
    return D_NOTE_RENAME;
}

/** @brief A process's exit code as the wait status xnu would give for it. */
static int64_t wait_status(DWORD code)
{
    switch (code) {
    case 0xC0000005u:
    case 0xC0000006u:
    case 0xC00000FDu:
    case 0x80000001u:
        return D_SIGSEGV;
    case 0x80000002u:
        return D_SIGBUS;
    case 0xC000001Du:
    case 0xC0000096u:
        return D_SIGILL;
    case 0xC000008Du:
    case 0xC000008Eu:
    case 0xC000008Fu:
    case 0xC0000090u:
    case 0xC0000091u:
    case 0xC0000092u:
    case 0xC0000093u:
    case 0xC0000094u:
    case 0xC0000095u:
        return D_SIGFPE;
    case 0x80000003u:
    case 0x80000004u:
        return D_SIGTRAP;
    case 0xC000013Au:
        return D_SIGINT;
    case 0xC0000409u:
        return D_SIGABRT;
    default:
        return (int64_t)(code & 0xff) << 8;
    }
}

static int put(mh_kev *ev, int n, int max, uint64_t key, int kind, uint32_t fflags, int64_t data)
{
    if (n < max)
        ev[n] = (mh_kev){ .key = key, .kind = kind, .fflags = fflags, .data = data };
    return n < max ? n + 1 : n;
}

static HANDLE dup_of(HANDLE h)
{
    HANDLE d = NULL;
    if (!DuplicateHandle(GetCurrentProcess(), h, GetCurrentProcess(), &d, 0, FALSE, DUPLICATE_SAME_ACCESS))
        return NULL;
    return d;
}

static bool async_capable(HANDLE h)
{
    ULONG mode = 0;
    nt_iosb io;
    return g_query && g_query(h, &io, &mode, sizeof mode, MODE_INFO) >= 0 && !(mode & 0x30);
}

static void count_polled(mh_kset *s)
{
    LONG k = 0, f = 0;
    for (size_t i = 0; i < s->n; i++) {
        k += s->w[i]->parked || s->w[i]->src == SRC_MEASURE;
        f += s->w[i]->src == SRC_DIR;
    }
    InterlockedExchange(&s->polled, k);
    InterlockedExchange(&s->files, f);
}

/** @brief Sets up w's source for descriptor handle h (the set's lock held, h's pending helper reads stopped). */
static int64_t watch_fd(mh_kset *s, watch *w, HANDLE h, uint32_t fflags)
{
    (void)fflags;
    uint32_t type = classify(h);
    if (!type)
        return -D_EINVAL;
    w->type = type;
    if (w->kind == MH_K_VNODE) {
        if (type == MH_KT_PIPE || type == MH_KT_SOCKET)
            return -D_EINVAL;
        if (type != MH_KT_FILE)
            return 0;
    } else {
        mh_kstate st;
        int64_t rc = measure(h, type, w->kind, 0, &st);
        if (rc != 0)
            return rc;
        w->ready = st.ready;
        w->data = st.data;
        w->eof = st.eof;
        if ((type == MH_KT_FILE && w->kind == MH_K_WRITE) || (type == MH_KT_TTY && w->kind == MH_K_WRITE))
            return 0;
    }
    if (type == MH_KT_SOCKET) {
        w->h = h;
        w->src = sock_start(s) ? SRC_SOCK : SRC_MEASURE;
        return 0;
    }
    w->h = dup_of(h);
    if (!w->h)
        return -D_ENOMEM;
    if (type == MH_KT_FILE) {
        w->ev = CreateEventW(NULL, TRUE, FALSE, NULL);
        w->buf = malloc(DIR_BUF);
        w->src = SRC_DIR;
        if (!w->ev || !w->buf || !file_snap(w->h, &w->was) || !dir_open(w) || !dir_read(w)) {
            if (w->dir)
                CloseHandle(w->dir);
            w->dir = NULL;
            if (w->ev)
                CloseHandle(w->ev);
            free(w->buf);
            w->ev = NULL;
            w->buf = NULL;
            w->src = SRC_NONE;
        }
        return 0;
    }
    if (type == MH_KT_TTY) {
        w->src = SRC_CONS;
        return 0;
    }
    if (w->kind == MH_K_WRITE) {
        w->src = SRC_MEASURE;
        return 0;
    }
    if (async_capable(w->h)) {
        w->ev = CreateEventW(NULL, TRUE, FALSE, NULL);
        if (w->ev) {
            w->src = SRC_OVL;
            return 0;
        }
    }
    w->go = CreateEventW(NULL, FALSE, FALSE, NULL);
    w->idle = CreateEventW(NULL, TRUE, TRUE, NULL);
    w->thread = w->go && w->idle ? CreateThread(NULL, 0, helper_main, w, 0, NULL) : NULL;
    if (!w->thread) {
        if (w->go)
            CloseHandle(w->go);
        if (w->idle)
            CloseHandle(w->idle);
        w->go = w->idle = NULL;
        w->src = SRC_MEASURE;
        return 0;
    }
    w->src = SRC_HELPER;
    return 0;
}

/** @brief Arms again the helper reads quiesce stopped that no pass has measured (the set's lock held). */
static void resume(mh_kset *s)
{
    for (size_t i = 0; i < s->n; i++) {
        watch *w = s->w[i];
        if (w->need && w->src == SRC_HELPER) {
            w->need = false;
            if (!w->parked)
                arm_read(w);
        }
    }
}

int64_t mh_kset_add(mh_kset *s, uint64_t key, int kind, int64_t target, uint32_t fflags)
{
    init();
    watch *w = calloc(1, sizeof *w);
    if (!w)
        return -D_ENOMEM;
    w->s = s;
    w->key = key;
    w->kind = kind;
    int64_t rc = 0;
    AcquireSRWLockExclusive(&s->lock);
    if (s->n == s->cap) {
        size_t cap = s->cap ? s->cap * 2 : 16;
        watch **nw = realloc(s->w, cap * sizeof *nw);
        if (!nw) {
            ReleaseSRWLockExclusive(&s->lock);
            free(w);
            return -D_ENOMEM;
        }
        s->w = nw;
        s->cap = cap;
    }
    if (kind == MH_K_PROC) {
        w->h = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, (DWORD)target);
        if (!w->h && GetLastError() == ERROR_ACCESS_DENIED)
            rc = (fflags & D_NOTE_EXITSTATUS) ? -D_EACCES : 0;
        else if (!w->h)
            rc = -D_ESRCH;
        else if (WaitForSingleObject(w->h, 0) == WAIT_OBJECT_0)
            rc = -D_ESRCH;
        else
            w->src = SRC_PROC;
        if (rc == 0 && w->h)
            reg(w, w->h);
    } else if (kind == MH_K_READ || kind == MH_K_WRITE || kind == MH_K_VNODE) {
        intptr_t oh = _get_osfhandle((int)target);
        if (oh == -1 || oh == -2) {
            rc = -D_EBADF;
        } else {
            quiesce(s, (HANDLE)oh);
            rc = watch_fd(s, w, (HANDLE)oh, fflags);
        }
    }
    if (rc != 0) {
        if (w->h && w->src != SRC_SOCK)
            CloseHandle(w->h);
        free(w);
        resume(s);
        ReleaseSRWLockExclusive(&s->lock);
        return rc;
    }
    s->w[s->n++] = w;
    arm(w);
    resume(s);
    count_polled(s);
    bool tick = w->parked || w->src == SRC_MEASURE;
    ReleaseSRWLockExclusive(&s->lock);
    if (tick)
        ReleaseSemaphore(s->sem, 1, NULL);
    return 0;
}

void mh_kset_del(mh_kset *s, uint64_t key, int kind, int64_t target)
{
    (void)kind;
    (void)target;
    AcquireSRWLockExclusive(&s->lock);
    for (size_t i = 0; i < s->n; i++)
        if (s->w[i]->key == key) {
            watch *w = s->w[i];
            s->w[i] = s->w[--s->n];
            drop_watch(w);
            break;
        }
    count_polled(s);
    ReleaseSRWLockExclusive(&s->lock);
}

void mh_kset_wait(mh_kset *s, int64_t timeout_ns)
{
    if (s->polled > 0 && (timeout_ns < 0 || timeout_ns > POLL_NS))
        timeout_ns = POLL_NS;
    bool woke = false;
    if (timeout_ns == 0) {
        woke = WaitForSingleObject(s->sem, 0) == WAIT_OBJECT_0;
    } else if (timeout_ns < 0) {
        woke = WaitForSingleObject(s->sem, INFINITE) == WAIT_OBJECT_0;
    } else if (s->timer && InterlockedCompareExchange(&s->timer_busy, 1, 0) == 0) {
        LARGE_INTEGER due = { .QuadPart = -((timeout_ns + 99) / 100) };
        if (SetWaitableTimer(s->timer, &due, 0, NULL, NULL, FALSE)) {
            HANDLE h[2] = { s->sem, s->timer };
            woke = WaitForMultipleObjects(2, h, FALSE, INFINITE) == WAIT_OBJECT_0;
            CancelWaitableTimer(s->timer);
        } else {
            woke = WaitForSingleObject(s->sem, (DWORD)((timeout_ns + 999999) / 1000000)) == WAIT_OBJECT_0;
        }
        InterlockedExchange(&s->timer_busy, 0);
    } else {
        woke = WaitForSingleObject(s->sem, (DWORD)((timeout_ns + 999999) / 1000000)) == WAIT_OBJECT_0;
    }
    while (woke && WaitForSingleObject(s->sem, 0) == WAIT_OBJECT_0) {
    }
}

/** @brief Measures w's descriptor and reports an edge: ready now and not before, more data, or EOF newly seen. */
static int edge(watch *w, mh_kev *ev, int n, int max)
{
    mh_kstate st;
    if (measure(w->h, w->type, w->kind, 0, &st) != 0)
        return n;
    bool fire = st.ready && (!w->ready || st.data > w->data || (st.eof && !w->eof));
    w->ready = st.ready;
    w->data = st.data;
    w->eof = st.eof;
    return fire ? put(ev, n, max, w->key, w->kind, 0, 0) : n;
}

int64_t mh_kset_take(mh_kset *s, mh_kev *ev, int max)
{
    int n = 0;
    AcquireSRWLockExclusive(&s->lock);
    bool dirty = InterlockedExchange(&s->dirty, 0) != 0;
    bool pipes = false;
    for (size_t i = 0; i < s->n; i++) {
        watch *w = s->w[i];
        w->need = w->need || w->fired || w->parked || w->src == SRC_MEASURE;
        pipes |= w->need && w->type == MH_KT_PIPE;
    }
    if (pipes)
        for (size_t i = 0; i < s->n; i++)
            if (s->w[i]->need && s->w[i]->type == MH_KT_PIPE)
                quiesce(s, s->w[i]->h);
    for (size_t i = 0; i < s->n && n < max; i++) {
        watch *w = s->w[i];
        switch (w->src) {
        case SRC_PROC:
            if (!w->done && WaitForSingleObject(w->h, 0) == WAIT_OBJECT_0) {
                DWORD code = 0;
                GetExitCodeProcess(w->h, &code);
                w->done = true;
                n = put(ev, n, max, w->key, MH_K_PROC, D_NOTE_EXIT, wait_status(code));
            }
            break;
        case SRC_DIR: {
            bool done = WaitForSingleObject(w->ev, 0) == WAIT_OBJECT_0;
            if (!done && !dirty)
                break;
            if (w->kind == MH_K_VNODE) {
                uint32_t f = done ? dir_event(w) : snap_bits(w) | moved(w);
                if (f)
                    n = put(ev, n, max, w->key, MH_K_VNODE, f, 0);
            } else {
                if (done)
                    dir_event(w);
                n = edge(w, ev, n, max);
            }
            break;
        }
        case SRC_HELPER:
        case SRC_OVL:
        case SRC_SOCK:
        case SRC_CONS:
        case SRC_MEASURE:
            if (!w->need)
                break;
            stop(w);
            if (w->src == SRC_CONS && w->fired)
                cons_drop(w->h);
            if (w->src == SRC_HELPER && InterlockedExchange(&w->failed, 0))
                w->src = SRC_MEASURE;
            n = edge(w, ev, n, max);
            arm(w);
            break;
        default:
            break;
        }
        InterlockedExchange(&w->fired, 0);
        w->need = false;
    }
    resume(s);
    count_polled(s);
    ReleaseSRWLockExclusive(&s->lock);
    return n;
}

void mh_kset_wake(mh_kset *s, uint32_t n) { ReleaseSemaphore(s->sem, n ? (LONG)n : 1, NULL); }

int64_t mh_kset_probe(mh_kset *s, int fd, int kind, int64_t lowat, mh_kstate *out)
{
    init();
    intptr_t oh = _get_osfhandle(fd);
    if (oh == -1 || oh == -2)
        return -D_EBADF;
    HANDLE h = (HANDLE)oh;
    if (!s || GetFileType(h) != FILE_TYPE_PIPE) {
        uint32_t type = classify(h);
        return type ? measure(h, type, kind, lowat, out) : -D_EINVAL;
    }
    AcquireSRWLockExclusive(&s->lock);
    quiesce(s, h);
    uint32_t type = classify(h);
    int64_t rc = type ? measure(h, type, kind, lowat, out) : -D_EINVAL;
    resume(s);
    ReleaseSRWLockExclusive(&s->lock);
    return rc;
}

bool mhk_win_hold(int fd)
{
    intptr_t oh = _get_osfhandle(fd);
    if (oh == -1 || oh == -2 || GetFileType((HANDLE)oh) != FILE_TYPE_PIPE)
        return false;
    AcquireSRWLockShared(&g_sets_lock);
    for (mh_kset *s = g_sets; s; s = s->next) {
        AcquireSRWLockExclusive(&s->lock);
        quiesce(s, (HANDLE)oh);
    }
    return true;
}

void mhk_win_touched(int fd)
{
    if (fd >= 0) {
        intptr_t oh = _get_osfhandle(fd);
        if (oh == -1 || oh == -2 || GetFileType((HANDLE)oh) != FILE_TYPE_DISK)
            return;
    }
    AcquireSRWLockShared(&g_sets_lock);
    for (mh_kset *s = g_sets; s; s = s->next)
        if (s->files > 0) {
            InterlockedExchange(&s->dirty, 1);
            ReleaseSemaphore(s->sem, 1, NULL);
        }
    ReleaseSRWLockShared(&g_sets_lock);
}

void mhk_win_release(void)
{
    for (mh_kset *s = g_sets; s; s = s->next) {
        resume(s);
        ReleaseSRWLockExclusive(&s->lock);
    }
    ReleaseSRWLockShared(&g_sets_lock);
}

#endif

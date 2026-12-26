/**
 * @file test_mhost_k.c
 * @brief The host readiness set (mhost.h's mh_kset_*) on its own, on every host: a wait sleeps until a watched
 * descriptor changes, with no early returns to look again (so nothing is polled that the host can wait on), across
 * more watched pipes and files than WaitForMultipleObjects takes; a socket, the layer's own write to a file and (on
 * Windows) a key pressed in a console wake a wait the same way; and wakes posted from other threads are never lost.
 */
#include "mac_priv.h"
#include "mhost.h"
#include "runner.h"

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#if defined(_WIN32)
#include <winsock2.h>
#include <fcntl.h>
#include <io.h>
#include <sys/stat.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#endif

enum {
    HK_PIPES = 80,
    HK_FILES = 70,
    HK_QUIET_MS = 150,
    HK_ROUNDS = 300,
};

static uint64_t hk_ms(void)
{
#if defined(_WIN32)
    return GetTickCount64();
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000;
#endif
}

static void hk_sleep(int ms)
{
#if defined(_WIN32)
    Sleep((DWORD)ms);
#else
    usleep((useconds_t)ms * 1000);
#endif
}

static int hk_pipe(int fd[2])
{
#if defined(_WIN32)
    return _pipe(fd, 16384, _O_BINARY | _O_NOINHERIT);
#else
    return pipe(fd);
#endif
}

static int hk_sockets(int fd[2])
{
#if defined(_WIN32)
    WSADATA wd;
    if (WSAStartup(MAKEWORD(2, 2), &wd) != 0)
        return -1;
    SOCKET l = WSASocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, NULL, 0, 0), c = INVALID_SOCKET, a = INVALID_SOCKET;
    struct sockaddr_in at = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    int al = sizeof at;
    if (l != INVALID_SOCKET && bind(l, (struct sockaddr *)&at, sizeof at) == 0 && listen(l, 1) == 0 &&
        getsockname(l, (struct sockaddr *)&at, &al) == 0 && (c = WSASocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, NULL, 0, 0)) != INVALID_SOCKET &&
        connect(c, (struct sockaddr *)&at, sizeof at) == 0)
        a = accept(l, NULL, NULL);
    if (l != INVALID_SOCKET)
        closesocket(l);
    if (a == INVALID_SOCKET)
        return -1;
    fd[0] = _open_osfhandle((intptr_t)a, _O_BINARY);
    fd[1] = _open_osfhandle((intptr_t)c, _O_BINARY);
    return 0;
#else
    return socketpair(AF_UNIX, SOCK_STREAM, 0, fd);
#endif
}

static int hk_write(int fd, const char *s)
{
#if defined(_WIN32)
    return _write(fd, s, (unsigned)strlen(s));
#else
    return (int)write(fd, s, strlen(s));
#endif
}

static void hk_close(int fd)
{
#if defined(_WIN32)
    _close(fd);
#else
    close(fd);
#endif
}

typedef struct hk_job {
    int fd;
    int delay_ms;
    const char *path;
    atomic_int done;
} hk_job;

static void hk_write_later(void *p)
{
    hk_job *j = p;
    hk_sleep(j->delay_ms);
    hk_write(j->fd, "x");
    atomic_store(&j->done, 1);
}

static void hk_chmod_later(void *p)
{
    hk_job *j = p;
    hk_sleep(j->delay_ms);
#if defined(_WIN32)
    _chmod(j->path, _S_IREAD);
#else
    chmod(j->path, 0400);
#endif
    atomic_store(&j->done, 1);
}

/** @brief Waits (5 s at most per wait) until key shows up in the set's changes: the number of waits that returned
 * before job j had made its change (a set that polls returns many times), or -1 when the change did not come or
 * another key came instead; *ms gets the time it took. */
static int hk_until(mh_kset *s, hk_job *j, uint64_t key, int kind, uint32_t fflags, uint64_t *ms)
{
    uint64_t t0 = hk_ms();
    int early = 0;
    for (int waits = 1; waits < 1000; waits++) {
        mh_kset_wait(s, 5000000000ll);
        if (j && !atomic_load(&j->done))
            early++;
        mh_kev ev[64];
        int64_t n = mh_kset_take(s, ev, 64);
        for (int64_t i = 0; i < n; i++) {
            if (ev[i].key != key || ev[i].kind != kind || (fflags && !(ev[i].fflags & fflags))) {
                fprintf(stderr, "  unexpected change: key %llu kind %d fflags 0x%x\n", (unsigned long long)ev[i].key, ev[i].kind,
                        ev[i].fflags);
                return -1;
            }
            *ms = hk_ms() - t0;
            return early;
        }
        if (hk_ms() - t0 > 5000)
            return -1;
    }
    return -1;
}

/** @brief Takes the changes setting up the watches made (creating a file in a watched directory is one) until the
 * set has been quiet for 100 ms. */
static void hk_settle(mh_kset *s)
{
    mh_kev ev[64];
    uint64_t quiet = hk_ms();
    while (hk_ms() - quiet < 100) {
        mh_kset_wait(s, 20000000);
        if (mh_kset_take(s, ev, 64) > 0)
            quiet = hk_ms();
    }
}

static void hk_join(hk_job *j)
{
    while (!atomic_load(&j->done))
        hk_sleep(1);
}

TEST(mhost_k_pipe_waits_sleep_until_a_write_past_64_descriptors)
{
    mh_kset *s = mh_kset_new();
    CHECK(s != NULL);
    int fd[HK_PIPES][2];
    for (int i = 0; i < HK_PIPES; i++) {
        CHECK_EQ(hk_pipe(fd[i]), 0);
        CHECK_EQ(mh_kset_add(s, 100 + (uint64_t)i, MH_K_READ, fd[i][0], 0), 0);
    }
    hk_settle(s);
    hk_job j = { .fd = fd[HK_PIPES - 3][1], .delay_ms = HK_QUIET_MS };
    CHECK_EQ(mh_kthread(hk_write_later, &j), 0);
    uint64_t ms = 0;
    int early = hk_until(s, &j, 100 + HK_PIPES - 3, MH_K_READ, 0, &ms);
    hk_join(&j);
    CHECK(early >= 0);
    CHECK(early <= 2);
    CHECK(ms + 20 >= HK_QUIET_MS);
    mh_kstate st;
    CHECK_EQ(mh_kset_probe(s, fd[HK_PIPES - 3][0], MH_K_READ, 0, &st), 0);
    CHECK(st.ready);
    CHECK_EQ(st.data, 1);
    hk_close(fd[HK_PIPES - 3][1]);
    early = hk_until(s, NULL, 100 + HK_PIPES - 3, MH_K_READ, 0, &ms);
    CHECK(early >= 0);
    CHECK_EQ(mh_kset_probe(s, fd[HK_PIPES - 3][0], MH_K_READ, 0, &st), 0);
    CHECK(st.eof);
    CHECK_EQ(st.data, 1);
    mh_kset_free(s);
    for (int i = 0; i < HK_PIPES; i++) {
        hk_close(fd[i][0]);
        if (i != HK_PIPES - 3)
            hk_close(fd[i][1]);
    }
}

TEST(mhost_k_socket_waits_sleep_until_a_write)
{
    mh_kset *s = mh_kset_new();
    CHECK(s != NULL);
    int fd[2];
    CHECK_EQ(hk_sockets(fd), 0);
    CHECK_EQ(mh_kset_add(s, 7, MH_K_READ, fd[0], 0), 0);
    hk_job j = { .fd = fd[1], .delay_ms = HK_QUIET_MS };
    CHECK_EQ(mh_kthread(hk_write_later, &j), 0);
    uint64_t ms = 0;
    int early = hk_until(s, &j, 7, MH_K_READ, 0, &ms);
    hk_join(&j);
    CHECK(early >= 0);
    CHECK(early <= 2);
    CHECK(ms + 20 >= HK_QUIET_MS);
    mh_kstate st;
    CHECK_EQ(mh_kset_probe(s, fd[0], MH_K_READ, 0, &st), 0);
    CHECK_EQ(st.type, MH_KT_SOCKET);
    CHECK_EQ(st.data, 1);
    mh_kset_free(s);
    hk_close(fd[0]);
    hk_close(fd[1]);
}

TEST(mhost_k_vnode_waits_sleep_until_a_change_past_64_files)
{
    char dir[1024], path[HK_FILES][1100];
    CHECK(t_mkdtemp(dir, sizeof dir, "mhost-k-XXXXXX"));
    mh_kset *s = mh_kset_new();
    CHECK(s != NULL);
    int fd[HK_FILES];
    for (int i = 0; i < HK_FILES; i++) {
        snprintf(path[i], sizeof path[i], "%s/f%d", dir, i);
#if defined(_WIN32)
        fd[i] = _open(path[i], _O_RDWR | _O_CREAT | _O_BINARY, _S_IREAD | _S_IWRITE);
#else
        fd[i] = open(path[i], O_RDWR | O_CREAT, 0644);
#endif
        CHECK(fd[i] >= 0);
        CHECK_EQ(mh_kset_add(s, 500 + (uint64_t)i, MH_K_VNODE, fd[i], 0x3f), 0);
    }
    hk_settle(s);
    hk_job j = { .path = path[HK_FILES - 2], .delay_ms = HK_QUIET_MS };
    CHECK_EQ(mh_kthread(hk_chmod_later, &j), 0);
    uint64_t ms = 0;
    int early = hk_until(s, &j, 500 + HK_FILES - 2, MH_K_VNODE, 0x8, &ms);
    hk_join(&j);
    CHECK(early >= 0);
    CHECK(early <= 2);
    CHECK(ms + 20 >= HK_QUIET_MS);
    mh_kset_free(s);
    for (int i = 0; i < HK_FILES; i++) {
        hk_close(fd[i]);
#if defined(_WIN32)
        _chmod(path[i], _S_IREAD | _S_IWRITE);
        _unlink(path[i]);
#else
        unlink(path[i]);
#endif
    }
    rmdir(dir);
}

typedef struct hk_waker {
    mh_kset *s;
    atomic_uint *token;
    atomic_uint *ack;
    int rounds;
    atomic_int done;
} hk_waker;

static void hk_wake_rounds(void *p)
{
    hk_waker *w = p;
    for (int r = 1; r <= w->rounds; r++) {
        atomic_store(w->token, (unsigned)r);
        mh_kset_wake(w->s, 1);
        while (atomic_load(w->ack) != (unsigned)r)
            hk_sleep(0);
    }
    atomic_store(&w->done, 1);
}

TEST(mhost_k_wakes_from_other_threads_are_never_lost)
{
    mh_kset *s = mh_kset_new();
    CHECK(s != NULL);
    atomic_uint token = 0, ack = 0;
    hk_waker w = { .s = s, .token = &token, .ack = &ack, .rounds = HK_ROUNDS };
    CHECK_EQ(mh_kthread(hk_wake_rounds, &w), 0);
    int timeouts = 0;
    while (atomic_load(&ack) < HK_ROUNDS) {
        uint64_t t0 = hk_ms();
        while (atomic_load(&token) == atomic_load(&ack)) {
            mh_kset_wait(s, 2000000000ll);
            if (atomic_load(&token) == atomic_load(&ack) && hk_ms() - t0 >= 1900) {
                timeouts++;
                break;
            }
        }
        if (timeouts)
            break;
        atomic_store(&ack, atomic_load(&token));
    }
    atomic_store(&ack, HK_ROUNDS);
    while (!atomic_load(&w.done))
        hk_sleep(1);
    CHECK_EQ(timeouts, 0);
    mh_kset_free(s);
}

TEST(mhost_k_vnode_sees_the_layers_own_writes)
{
    char dir[1024], path[1100];
    CHECK(t_mkdtemp(dir, sizeof dir, "mhost-kw-XXXXXX"));
    snprintf(path, sizeof path, "%s/f", dir);
#if defined(_WIN32)
    int fd = _open(path, _O_RDWR | _O_CREAT | _O_BINARY, _S_IREAD | _S_IWRITE);
#else
    int fd = open(path, O_RDWR | O_CREAT, 0644);
#endif
    CHECK(fd >= 0);
    mh_kset *s = mh_kset_new();
    CHECK(s != NULL);
    CHECK_EQ(mh_kset_add(s, 9, MH_K_VNODE, fd, 0x3f), 0);
    hk_settle(s);
    CHECK_EQ(mh_write(fd, "ab", 2), 2);
    uint64_t ms = 0;
    CHECK(hk_until(s, NULL, 9, MH_K_VNODE, 0x4, &ms) >= 0);
    CHECK(ms < 1000);
    mh_kset_free(s);
    hk_close(fd);
#if defined(_WIN32)
    _unlink(path);
#else
    unlink(path);
#endif
    rmdir(dir);
}

#if defined(_WIN32)
typedef struct hk_keys {
    HANDLE in;
    hk_job j;
} hk_keys;

static void hk_press_later(void *p)
{
    hk_keys *k = p;
    INPUT_RECORD r[2];
    memset(r, 0, sizeof r);
    r[0].EventType = FOCUS_EVENT;
    r[0].Event.FocusEvent.bSetFocus = TRUE;
    DWORD n = 0;
    WriteConsoleInputW(k->in, r, 1, &n);
    hk_sleep(HK_QUIET_MS);
    r[1].EventType = KEY_EVENT;
    r[1].Event.KeyEvent.bKeyDown = TRUE;
    r[1].Event.KeyEvent.wRepeatCount = 1;
    r[1].Event.KeyEvent.uChar.UnicodeChar = L'q';
    WriteConsoleInputW(k->in, &r[1], 1, &n);
    atomic_store(&k->j.done, 1);
}

TEST(mhost_k_console_waits_sleep_until_a_key_press)
{
    if (!GetConsoleWindow())
        AllocConsole();
    HANDLE in = CreateFileW(L"CONIN$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    CHECK(in != INVALID_HANDLE_VALUE);
    FlushConsoleInputBuffer(in);
    int fd = _open_osfhandle((intptr_t)in, _O_BINARY);
    CHECK(fd >= 0);
    mh_kset *s = mh_kset_new();
    CHECK(s != NULL);
    CHECK_EQ(mh_kset_add(s, 11, MH_K_READ, fd, 0), 0);
    hk_settle(s);
    hk_keys k = { .in = in };
    CHECK_EQ(mh_kthread(hk_press_later, &k), 0);
    uint64_t ms = 0;
    int early = hk_until(s, &k.j, 11, MH_K_READ, 0, &ms);
    hk_join(&k.j);
    CHECK(early >= 0);
    CHECK(early <= 2);
    CHECK(ms + 20 >= HK_QUIET_MS);
    mh_kstate st;
    CHECK_EQ(mh_kset_probe(s, fd, MH_K_READ, 0, &st), 0);
    CHECK_EQ(st.type, MH_KT_TTY);
    CHECK_EQ(st.data, 1);
    mh_kset_free(s);
    FlushConsoleInputBuffer(in);
    _close(fd);
}
#endif

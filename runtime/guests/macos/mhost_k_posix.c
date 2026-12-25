/**
 * @file mhost_k_posix.c
 * @brief mhost.h's kqueue helpers every POSIX host shares (Linux, Android, macOS, iOS): the detached host thread the
 * layer's event poller runs on, and the state of a descriptor as xnu's read and write filters report it, measured from
 * the descriptor's type, its queued bytes (FIONREAD), poll's hang-up and error bits and, for a pipe, xnu's buffer of
 * 16 KiB that grows to 64 KiB (sys_pipe.c). Linux and Android use it; macOS and iOS ask their own kernel instead.
 */
#if !defined(_WIN32)

#include "mac_priv.h"
#include "mhost.h"
#include "mhost_k.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

enum {
    D_EINVAL = 22,
    D_PIPE_SIZE = 16384,
    D_BIG_PIPE_SIZE = 65536,
    D_PIPE_BUF = 512,
    D_SO_SNDLOWAT = 2048,
};

typedef struct start {
    void (*fn)(void *);
    void *arg;
} start;

static void *thread_main(void *p)
{
    start s = *(start *)p;
    free(p);
    s.fn(s.arg);
    return NULL;
}

int64_t mh_kthread(void (*fn)(void *), void *arg)
{
    start *s = malloc(sizeof *s);
    if (!s)
        return -12;
    s->fn = fn;
    s->arg = arg;
    pthread_attr_t attr;
    if (pthread_attr_init(&attr) != 0) {
        free(s);
        return -12;
    }
    pthread_t t;
    int rc = pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    if (rc == 0)
        rc = pthread_create(&t, &attr, thread_main, s);
    pthread_attr_destroy(&attr);
    if (rc != 0) {
        free(s);
        return -(int64_t)mac_errno(rc);
    }
    return 0;
}

int64_t mhk_type(int fd, uint32_t *type)
{
    struct stat st;
    if (fstat(fd, &st) != 0)
        return -(int64_t)mac_errno(errno);
    if (S_ISREG(st.st_mode))
        *type = MH_KT_FILE;
    else if (S_ISFIFO(st.st_mode))
        *type = MH_KT_PIPE;
    else if (S_ISSOCK(st.st_mode))
        *type = MH_KT_SOCKET;
    else if (S_ISCHR(st.st_mode) && isatty(fd))
        *type = MH_KT_TTY;
    else
        return -D_EINVAL;
    return 0;
}

static int64_t queued(int fd)
{
    int n = 0;
    return ioctl(fd, FIONREAD, &n) == 0 ? n : 0;
}

int64_t mhk_probe_posix(int fd, int kind, int64_t lowat, mh_kstate *out)
{
    out->ready = out->eof = false;
    out->error = 0;
    out->data = 0;
    int64_t rc = mhk_type(fd, &out->type);
    if (rc != 0)
        return rc;
    int acc = fcntl(fd, F_GETFL);
    acc = acc < 0 ? O_RDWR : (acc & O_ACCMODE);
    bool readable = acc != O_WRONLY, writable = acc != O_RDONLY;
    if (out->type == MH_KT_FILE) {
        if (kind == MH_K_READ) {
            struct stat st;
            off_t at = lseek(fd, 0, SEEK_CUR);
            if (fstat(fd, &st) != 0 || at < 0)
                return -(int64_t)mac_errno(errno);
            out->data = (int64_t)st.st_size - (int64_t)at;
            out->ready = out->data != 0;
        } else {
            out->data = 1;
            out->ready = true;
        }
        return 0;
    }
    struct pollfd p = { .fd = fd, .events = POLLIN | POLLOUT };
#if defined(POLLRDHUP)
    p.events |= POLLRDHUP;
#endif
    if (poll(&p, 1, 0) < 0)
        p.revents = 0;
    short hup = POLLHUP;
#if defined(POLLRDHUP)
    hup |= POLLRDHUP;
#endif
    if (out->type == MH_KT_PIPE) {
        out->eof = (p.revents & (hup | POLLERR)) != 0;
        if (out->eof) {
            out->ready = true;
            out->data = kind == MH_K_READ && readable ? queued(fd) : 0;
            return 0;
        }
        if (kind == MH_K_READ) {
            if (!readable)
                return 0;
            out->data = queued(fd);
            out->ready = out->data >= (lowat > 1 ? lowat : 1);
        } else {
            if (!writable)
                return 0;
            int64_t cnt = queued(fd), size = cnt < D_PIPE_SIZE ? D_PIPE_SIZE : D_BIG_PIPE_SIZE;
            out->data = cnt < size ? size - cnt : 0;
            out->ready = (p.revents & POLLOUT) && out->data >= (lowat > D_PIPE_BUF ? lowat : D_PIPE_BUF);
        }
        return 0;
    }
    if (out->type == MH_KT_SOCKET) {
        out->eof = (p.revents & hup) != 0;
        if (p.revents & POLLERR) {
            int e = 0;
            socklen_t n = sizeof e;
            if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &e, &n) == 0 && e)
                out->error = (uint32_t)mac_errno(e);
        }
        if (kind == MH_K_READ) {
            out->data = queued(fd);
            out->ready = out->eof || out->error || out->data >= (lowat > 1 ? lowat : 1);
        } else {
            int buf = 0;
            socklen_t n = sizeof buf;
            if (getsockopt(fd, SOL_SOCKET, SO_SNDBUF, &buf, &n) != 0)
                buf = 0;
            int64_t used = mhk_sock_outq(fd);
            out->data = buf > used ? buf - used : 0;
            out->ready = out->eof || out->error ||
                         ((p.revents & POLLOUT) && out->data >= (lowat > 0 ? lowat : D_SO_SNDLOWAT));
        }
        return 0;
    }
    if (kind == MH_K_READ) {
        out->data = queued(fd);
        out->eof = (p.revents & POLLHUP) != 0;
        out->ready = out->eof || out->data > 0;
    } else {
        out->data = (p.revents & POLLOUT) ? 1 : 0;
        out->ready = out->data != 0;
    }
    return 0;
}

#endif

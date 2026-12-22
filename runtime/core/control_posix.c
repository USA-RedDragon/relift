/**
 * @file control_posix.c
 * @brief The control bridge's transport on Linux, macOS and Android: a Unix socket of this user alone (control_int.h).
 * The socket is mode 0600, its folder must be this user's and closed to others, a client of another user is refused,
 * a socket a live process answers on is never replaced and a file that is not a socket never is.
 */
#if !defined(_WIN32)

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "control_int.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <unistd.h>

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

static int g_listen = -1;
static int g_fd[RL_CTL_CLIENTS];
static char g_path[sizeof(((struct sockaddr_un *)0)->sun_path)];
static bool g_init;

static void init_fds(void)
{
    if (g_init)
        return;
    for (int i = 0; i < RL_CTL_CLIENTS; i++)
        g_fd[i] = -1;
    g_init = true;
}

static void say(char *err, size_t n, const char *fmt, const char *a)
{
    if (err && n)
        snprintf(err, n, fmt, a);
}

/** @brief Whether something answers on the socket at path. */
static bool answers(const char *path)
{
    int s = socket(AF_UNIX, SOCK_STREAM, 0);
    if (s < 0)
        return false;
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    snprintf(a.sun_path, sizeof a.sun_path, "%s", path);
    bool up = connect(s, (struct sockaddr *)&a, sizeof a) == 0;
    close(s);
    return up;
}

static bool same_user(int fd)
{
#if defined(__linux__) || defined(__ANDROID__)
    struct ucred cred;
    socklen_t n = sizeof cred;
    return getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &n) == 0 && cred.uid == geteuid();
#else
    uid_t uid;
    gid_t gid;
    return getpeereid(fd, &uid, &gid) == 0 && uid == geteuid();
#endif
}

bool rl_ctl_io_open(const char *path, char *err, size_t err_size)
{
    init_fds();
    size_t len = strlen(path);
    if (len >= sizeof g_path) {
        if (err && err_size)
            snprintf(err, err_size, "path too long for a socket (%zu bytes; at most %zu bytes): %s", len,
                     sizeof g_path - 1, path);
        return false;
    }
    char dir[sizeof g_path];
    snprintf(dir, sizeof dir, "%s", path);
    char *slash = strrchr(dir, '/');
    if (slash == dir)
        slash[1] = 0;
    else if (slash)
        *slash = 0;
    else
        snprintf(dir, sizeof dir, ".");
    struct stat st;
    if (stat(dir, &st) != 0 || !S_ISDIR(st.st_mode)) {
        say(err, err_size, "the folder %s is not there", dir);
        return false;
    }
    if (st.st_uid != geteuid() || (st.st_mode & (S_IWGRP | S_IWOTH))) {
        say(err, err_size, "the folder %s must be yours and closed to others (not a shared folder)", dir);
        return false;
    }
    if (lstat(path, &st) == 0) {
        if (!S_ISSOCK(st.st_mode)) {
            say(err, err_size, "%s is there and is not a socket", path);
            return false;
        }
        if (answers(path)) {
            say(err, err_size, "a live process answers on %s", path);
            return false;
        }
        unlink(path);
    }
    int s = socket(AF_UNIX, SOCK_STREAM, 0);
    if (s < 0) {
        say(err, err_size, "no socket: %s", strerror(errno));
        return false;
    }
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    snprintf(a.sun_path, sizeof a.sun_path, "%s", path);
    mode_t old = umask(077);
    int rc = bind(s, (struct sockaddr *)&a, sizeof a);
    umask(old);
    if (rc != 0 || chmod(path, 0600) != 0 || listen(s, RL_CTL_CLIENTS) != 0) {
        say(err, err_size, "cannot listen: %s", strerror(errno));
        close(s);
        unlink(path);
        return false;
    }
    fcntl(s, F_SETFL, fcntl(s, F_GETFL) | O_NONBLOCK);
    fcntl(s, F_SETFD, FD_CLOEXEC);
    g_listen = s;
    snprintf(g_path, sizeof g_path, "%s", path);
    return true;
}

int rl_ctl_io_accept(void)
{
    if (g_listen < 0)
        return -1;
    for (;;) {
        int c = accept(g_listen, NULL, NULL);
        if (c < 0)
            return -1;
        if (!same_user(c)) {
            close(c);
            continue;
        }
        int slot = -1;
        for (int i = 0; i < RL_CTL_CLIENTS; i++)
            if (g_fd[i] < 0) {
                slot = i;
                break;
            }
        if (slot < 0) {
            static const char busy[] = "{\"id\":null,\"ok\":false,\"error\":\"busy\",\"message\":\"too many clients\"}\n";
            ssize_t ignored = send(c, busy, sizeof busy - 1, MSG_NOSIGNAL);
            (void)ignored;
            close(c);
            continue;
        }
        fcntl(c, F_SETFL, fcntl(c, F_GETFL) | O_NONBLOCK);
        fcntl(c, F_SETFD, FD_CLOEXEC);
#ifdef SO_NOSIGPIPE
        int one = 1;
        setsockopt(c, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
        g_fd[slot] = c;
        return slot;
    }
}

long rl_ctl_io_read(int id, void *buf, size_t n)
{
    if (id < 0 || id >= RL_CTL_CLIENTS || g_fd[id] < 0)
        return -1;
    ssize_t k = recv(g_fd[id], buf, n, 0);
    if (k > 0)
        return (long)k;
    if (k == 0)
        return -1;
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR ? 0 : -1;
}

bool rl_ctl_io_write(int id, const void *buf, size_t n)
{
    if (id < 0 || id >= RL_CTL_CLIENTS || g_fd[id] < 0)
        return false;
    const char *p = buf;
    int waited = 0;
    while (n) {
        ssize_t k = send(g_fd[id], p, n, MSG_NOSIGNAL);
        if (k > 0) {
            p += k;
            n -= (size_t)k;
            continue;
        }
        if (k < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
            struct pollfd pf = { g_fd[id], POLLOUT, 0 };
            poll(&pf, 1, 50);
            if ((waited += 50) > 1000)
                return false;
            continue;
        }
        return false;
    }
    return true;
}

void rl_ctl_io_close_client(int id)
{
    if (id >= 0 && id < RL_CTL_CLIENTS && g_fd[id] >= 0) {
        close(g_fd[id]);
        g_fd[id] = -1;
    }
}

void rl_ctl_io_close(void)
{
    for (int i = 0; i < RL_CTL_CLIENTS; i++)
        rl_ctl_io_close_client(i);
    if (g_listen >= 0) {
        close(g_listen);
        g_listen = -1;
        unlink(g_path);
    }
}

void rl_ctl_io_wait(unsigned ms)
{
    struct pollfd pf[RL_CTL_CLIENTS + 1];
    nfds_t n = 0;
    if (g_listen >= 0)
        pf[n++] = (struct pollfd){ g_listen, POLLIN, 0 };
    for (int i = 0; i < RL_CTL_CLIENTS; i++)
        if (g_fd[i] >= 0)
            pf[n++] = (struct pollfd){ g_fd[i], POLLIN, 0 };
    poll(pf, n, (int)ms);
}

#endif

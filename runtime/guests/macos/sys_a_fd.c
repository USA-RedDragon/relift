/**
 * @file sys_a_fd.c
 * @brief The descriptor calls as xnu's kern_descrip.c, sys_generic.c and vfs_syscalls.c answer them: dup and dup2
 * (the lowest free descriptor, the limit MIN(RLIMIT_NOFILE, kern.maxfilesperproc), EBADF past it), pipe (both ends
 * in the two result registers), getdtablesize, umask, fsync and fdatasync, truncate and ftruncate (EINVAL for a
 * negative length, a descriptor not open for writing or not a file; EFBIG past RLIMIT_FSIZE), flock, readv and writev
 * (1 to 1024 buffers of 16-byte struct iovec) and sync.
 */
#include "mhost.h"
#include "mhost_a.h"
#include "mhost_a_sock.h"
#include "sys_a.h"

#include <stdlib.h>
#include <string.h>

enum {
    E_BADF = 9,
    E_NOMEM = 12,
    E_FAULT = 14,
    E_INVAL = 22,
    E_MFILE = 24,
    E_FBIG = 27,
    E_NOTSUP = 45,
    UIO_MAXIOV = 1024,
};

static mac_fd *fd_get(uint64_t fd) { return fd < MAC_FDS && mac.fds[fd].used ? &mac.fds[fd] : NULL; }

int mac_fd_alloc(int from)
{
    int n = mac_nofile();
    for (int i = from < 0 ? 0 : from; i < n; i++)
        if (!mac.fds[i].used) {
            memset(&mac.fds[i], 0, sizeof mac.fds[i]);
            mac.fds[i].used = true;
            mac.fds[i].host = -1;
            return i;
        }
    return -1;
}

static int fd_release(int g)
{
    mac_fd *f = &mac.fds[g];
    int err = mac_kevent_close((uint64_t)g);
    if (err)
        return err;
    if (f->dtype == MAC_DTYPE_SOCKET) {
        mac_sock_close(f);
        return 0;
    }
    if (f->host > 2)
        mh_close(f->host);
    f->used = false;
    return 0;
}

static int dup_into(const mac_fd *from, int g)
{
    mac_fd *t = &mac.fds[g];
    int64_t h = -1;
    if (from->host >= 0) {
        h = from->dtype == MAC_DTYPE_SOCKET ? mhs_dup(from->host) : mh_dup(from->host);
        if (h < 0) {
            t->used = false;
            return (int)-h;
        }
    }
    *t = *from;
    t->host = (int)h;
    t->cloexec = false;
    mac_sock_hold(t);
    return 0;
}

int mac_fd_fcntl(mac_fd *f, uint32_t cmd, uint64_t arg, uint64_t r[2])
{
    if (f->kq && (cmd == 0 || cmd == 67 || (cmd == 2 && !(arg & 1))) && mac_kevent_is_guarded(f))
        return E_INVAL;
    if (cmd == 1) {
        r[0] = f->cloexec;
        return 0;
    }
    if (cmd == 2) {
        f->cloexec = (arg & 1) != 0;
        r[0] = 0;
        return 0;
    }
    if ((f->host < 0 && !f->kq) || (cmd != 0 && cmd != 67))
        return E_INVAL;
    int32_t from = (int32_t)arg;
    if (from < 0 || from >= mac_nofile())
        return E_INVAL;
    int g = mac_fd_alloc(from);
    if (g < 0)
        return E_MFILE;
    int err = dup_into(f, g);
    if (err)
        return err;
    mac.fds[g].cloexec = cmd == 67;
    r[0] = (uint64_t)g;
    return 0;
}

static int do_dup(uint64_t fd, uint64_t r[2])
{
    mac_fd *f = fd_get(fd);
    if (!f)
        return E_BADF;
    int g = mac_fd_alloc(0);
    if (g < 0)
        return E_MFILE;
    int err = dup_into(f, g);
    if (err)
        return err;
    r[0] = (uint64_t)g;
    return 0;
}

static int do_dup2(uint64_t from, uint64_t to, uint64_t r[2])
{
    mac_fd *f = fd_get((uint32_t)from);
    if (!f)
        return E_BADF;
    if ((uint32_t)to >= (uint32_t)mac_nofile())
        return E_BADF;
    r[0] = (uint32_t)to;
    if ((uint32_t)from == (uint32_t)to)
        return 0;
    mac_fd copy = *f;
    if (mac.fds[(uint32_t)to].used) {
        int err = fd_release((int)(uint32_t)to);
        if (err)
            return err;
    }
    mac.fds[(uint32_t)to].used = true;
    return dup_into(&copy, (int)(uint32_t)to);
}

static int do_pipe(uint64_t r[2])
{
    int a = mac_fd_alloc(0);
    if (a < 0)
        return E_MFILE;
    int b = mac_fd_alloc(a + 1);
    if (b < 0) {
        mac.fds[a].used = false;
        return E_MFILE;
    }
    int h[2];
    int64_t rc = mh_pipe(h);
    if (rc < 0) {
        mac.fds[a].used = mac.fds[b].used = false;
        return (int)-rc;
    }
    mac.fds[a].host = h[0];
    mac.fds[b].host = h[1];
    mac.fds[a].dtype = mac.fds[b].dtype = MAC_DTYPE_PIPE;
    r[0] = (uint64_t)a;
    r[1] = (uint64_t)b;
    return 0;
}

static bool is_file(const mac_fd *f)
{
    mh_file st;
    return f->host >= 0 && mac_fd_vnode(f) && mh_fstat(f->host, &st) == 0 && (st.mode & 0170000) == 0100000;
}

static int check_length(int64_t len)
{
    if (len < 0)
        return E_INVAL;
    if ((uint64_t)len > mac_rlimit_cur(1))
        return E_FBIG;
    return 0;
}

static bool writable(const mac_fd *f)
{
    int64_t m = f->host >= 0 ? mh_fd_access(f->host) : -1;
    return m == 1 || m == 2;
}

static int do_ftruncate(uint64_t fd, int64_t len)
{
    int err = check_length(len);
    if (err)
        return err;
    mac_fd *f = fd_get(fd);
    if (!f)
        return E_BADF;
    if (f->mem || !is_file(f) || !writable(f))
        return E_INVAL;
    int64_t rc = mh_ftruncate(f->host, len);
    return rc < 0 ? (int)-rc : 0;
}

static int do_truncate(uint64_t path_at, int64_t len)
{
    int err = check_length(len);
    if (err)
        return err;
    char path[1024], hp[1024];
    if (!mac_get_str(path, path_at, sizeof path))
        return E_FAULT;
    int64_t rc = mh_truncate(MH_CWD, mac_host_path(path, hp, sizeof hp), len);
    return rc < 0 ? (int)-rc : 0;
}

static int do_sync_fd(uint64_t fd, bool data)
{
    mac_fd *f = fd_get(fd);
    if (!f)
        return E_BADF;
    if (!mac_fd_vnode(f))
        return E_INVAL;
    if (f->mem)
        return 0;
    int64_t rc = mh_fsync(f->host, data);
    return rc < 0 ? (int)-rc : 0;
}

static int do_flock(uint64_t fd, uint64_t how)
{
    mac_fd *f = fd_get(fd);
    if (!f)
        return E_BADF;
    if (f->mem || f->host < 0 || !mac_fd_vnode(f))
        return E_NOTSUP;
    int op = (int)(uint32_t)how;
    if (!(op & 8) && !(op & 3))
        return E_BADF;
    int64_t rc = mh_flock(f->host, op & 8 ? 8 : (op & 2 ? 2 : 1) | (op & 4));
    return rc < 0 ? (int)-rc : 0;
}

static int do_vec(rl_ctx *c, bool write, uint64_t fd, uint64_t iov_at, uint64_t count, uint64_t r[2])
{
    if ((uint32_t)count == 0 || (uint32_t)count > UIO_MAXIOV)
        return E_INVAL;
    uint32_t n = (uint32_t)count;
    uint64_t (*v)[2] = malloc(sizeof *v * n);
    mh_iov *h = malloc(sizeof *h * n);
    if (!v || !h) {
        free(v);
        free(h);
        return E_NOMEM;
    }
    int err = 0;
    uint64_t total = 0;
    if (!mac_copyin(v, iov_at, 16ull * n))
        err = E_FAULT;
    for (uint32_t i = 0; !err && i < n; i++) {
        if (v[i][1] > INT64_MAX || total + v[i][1] > INT64_MAX)
            err = E_INVAL;
        else if (v[i][1] && !mac_user_span(v[i][0], v[i][1], write ? RL_VM_R : RL_VM_W))
            err = E_FAULT;
        total += v[i][1];
        h[i].base = v[i][1] ? mac_host(v[i][0]) : NULL;
        h[i].len = v[i][1];
    }
    mac_fd *f = fd_get(fd);
    if (!err && !f)
        err = E_BADF;
    if (!err && f->dtype == MAC_DTYPE_SOCKET && f->sock) {
        err = mac_sock_rw(f, write, h, (int)n, r);
    } else if (!err && f->host >= 0 && !f->mem) {
        int64_t k = write ? mh_writev(f->host, h, (int)n) : mh_readv(f->host, h, (int)n);
        if (k < 0)
            err = (int)-k;
        else
            r[0] = (uint64_t)k;
    } else if (!err) {
        uint64_t done = 0;
        for (uint32_t i = 0; !err && i < n; i++) {
            if (!v[i][1])
                continue;
            uint64_t a[8] = { fd, v[i][0], v[i][1], 0, 0, 0, 0, 0 }, one[2] = { 0, 0 };
            int pend = 0;
            int e = mac_bsd(c, NULL, write ? 4 : 3, a, one, &pend);
            if (e) {
                if (!done)
                    err = e;
                break;
            }
            done += one[0];
            if (one[0] < v[i][1])
                break;
        }
        r[0] = done;
    }
    free(v);
    free(h);
    return err;
}

int mac_sys_a_fd(rl_ctx *c, uint32_t nr, const uint64_t a[8], uint64_t r[2])
{
    r[0] = 0;
    switch (nr) {
    case 36:
        mh_sync();
        return 0;
    case 41:
        return do_dup((uint32_t)a[0], r);
    case 42:
        return do_pipe(r);
    case 60: {
        static bool known;
        static uint32_t mask;
        uint32_t host = mh_umask((uint32_t)a[0] & 0777);
        r[0] = known ? mask : host;
        mask = (uint32_t)a[0] & 07777;
        known = true;
        return 0;
    }
    case 89:
        r[0] = (uint64_t)mac_nofile();
        return 0;
    case 90:
        return do_dup2(a[0], a[1], r);
    case 95:
        return do_sync_fd((uint32_t)a[0], false);
    case 187:
        return do_sync_fd((uint32_t)a[0], true);
    case 120:
        return do_vec(c, false, (uint32_t)a[0], a[1], a[2], r);
    case 121:
        return do_vec(c, true, (uint32_t)a[0], a[1], a[2], r);
    case 131:
        return do_flock((uint32_t)a[0], a[1]);
    case 200:
        return do_truncate(a[0], (int64_t)a[1]);
    case 201:
        return do_ftruncate((uint32_t)a[0], (int64_t)a[1]);
    default:
        return E_INVAL;
    }
}
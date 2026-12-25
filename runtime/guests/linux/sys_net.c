/**
 * @file sys_net.c
 * @brief The socket batch calls sendmmsg and recvmmsg, over net.c's
 * sendmsg and recvmsg: each entry of the guest's struct mmsghdr array is one
 * sendmsg or recvmsg of its msghdr, its result written to the entry's
 * msg_len, with the kernel's rules for stopping, for a partial batch and for
 * the error a partial recvmmsg leaves for the next call.
 */
#include "arch.h"
#include "compat.h"
#include "gorder.h"
#include "lxmisc.h"

#include <string.h>

enum {
    LX_MSG_OOB = 0x1,
    LX_MSG_DONTWAIT = 0x40,
    LX_MSG_WAITFORONE = 0x10000,
    LX_MSG_CMSG_COMPAT = (int32_t)0x80000000,
    LX_UIO_MAXIOV = 1024,
    LX_MAX_SAVED = 64,
};

/** @brief An error a recvmmsg met after some datagrams, which the kernel keeps on the socket (sk_err) for the next call. */
typedef struct saved_err {
    int fd;
    int host;
    int64_t err;
} saved_err;

static lx_mutex g_lock = LX_MUTEX_INIT;
static saved_err g_saved[LX_MAX_SAVED];

/** @brief Bytes of the guest's struct mmsghdr: its msghdr, then the 32-bit msg_len, padded to the guest's long. */
static uint64_t mmsg_bytes(void) { return lx_arch_word == 8 ? 64 : 32; }

/** @brief Offset of msg_len in the guest's struct mmsghdr. */
static uint64_t len_off(void) { return lx_arch_word == 8 ? 56 : 28; }

/** @brief Offset of msg_flags in the guest's struct msghdr. */
static uint64_t flags_off(void) { return lx_arch_word == 8 ? 48 : 24; }

/** @brief The socket's host descriptor: -EBADF for no descriptor, -ENOTSOCK for one that is not a socket. */
static int sock_host(int fd)
{
    int h = lx_host_fd(fd);
    if (h < 0)
        return -L_EBADF;
    l_stat st;
    if (hio_fstat(h, &st) == 0 && (st.st_mode & L_S_IFMT) != L_S_IFSOCK)
        return -L_ENOTSOCK;
    return h;
}

/** @brief Takes the error a partial recvmmsg left on socket fd (host descriptor h), 0 when none. */
static int64_t take_saved(int fd, int h)
{
    int64_t e = 0;
    lx_mutex_lock(&g_lock);
    for (int i = 0; i < LX_MAX_SAVED; i++)
        if (g_saved[i].err && g_saved[i].fd == fd && g_saved[i].host == h) {
            e = g_saved[i].err;
            g_saved[i].err = 0;
        }
    lx_mutex_unlock(&g_lock);
    return e;
}

static void save(int fd, int h, int64_t err)
{
    lx_mutex_lock(&g_lock);
    int slot = 0;
    for (int i = 0; i < LX_MAX_SAVED; i++) {
        if (g_saved[i].fd == fd && g_saved[i].host == h) {
            slot = i;
            break;
        }
        if (!g_saved[i].err)
            slot = i;
    }
    g_saved[slot] = (saved_err){ fd, h, err };
    lx_mutex_unlock(&g_lock);
}

/** @brief The bytes the iovec array of the msghdr at addr holds, for telling a short send; -errno for a bad header or vector. */
static int64_t msg_bytes(uint64_t addr)
{
    l_msghdr m;
    if (!lx_get_msghdr(addr, &m))
        return -L_EFAULT;
    static _Thread_local uint64_t v[LX_UIO_MAXIOV][2];
    uint64_t total;
    if (m.iovlen > LX_UIO_MAXIOV)
        return -L_EMSGSIZE;
    int64_t r = lx_iov_get(m.iov, m.iovlen, v, &total, RL_VM_R);
    return r < 0 ? r : (int64_t)total;
}

static int64_t sys_sendmmsg(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    int fd = (int)a[0];
    uint64_t vec = a[1];
    uint32_t vlen = (uint32_t)a[2], flags = (uint32_t)a[3];
    if (lx_arch_word == 8 && (flags & (uint32_t)LX_MSG_CMSG_COMPAT))
        return -L_EINVAL;
    flags &= ~(uint32_t)LX_MSG_CMSG_COMPAT;
    if (vlen > LX_UIO_MAXIOV)
        vlen = LX_UIO_MAXIOV;
    int h = sock_host(fd);
    if (h < 0)
        return h;
    lx_sys_fn *send = lx_net_call(NR_sendmsg);
    uint32_t done = 0;
    int64_t err = 0;
    while (done < vlen) {
        uint64_t entry = vec + (uint64_t)done * mmsg_bytes();
        int64_t want = msg_bytes(entry);
        uint64_t b[6] = { (uint64_t)fd, entry, flags, 0, 0, 0 };
        int64_t r = want < 0 ? want : send(c, mem, b);
        if (r < 0) {
            err = r;
            break;
        }
        if (!lx_put_u32(entry + len_off(), (uint32_t)r)) {
            err = -L_EFAULT;
            break;
        }
        done++;
        if (r < want)
            break;
    }
    return done ? (int64_t)done : err;
}

static int64_t sys_recvmmsg(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    int fd = (int)a[0];
    uint64_t vec = a[1], tsp = a[4];
    uint32_t vlen = (uint32_t)a[2], flags = (uint32_t)a[3];
    if (lx_arch_word == 8 && (flags & (uint32_t)LX_MSG_CMSG_COMPAT))
        return -L_EINVAL;
    flags &= ~(uint32_t)LX_MSG_CMSG_COMPAT;
    int64_t end = 0;
    if (tsp) {
        l_timespec ts;
        if (!lx_get_timespec(tsp, &ts))
            return -L_EFAULT;
        if (ts.sec < 0 || ts.nsec < 0 || ts.nsec >= 1000000000)
            return -L_EINVAL;
        int64_t ns = ts.sec > INT64_MAX / 1000000000 - 1 ? INT64_MAX / 2 : ts.sec * 1000000000ll + ts.nsec;
        end = (int64_t)rl_clock_ns() + ns;
    }
    int h = sock_host(fd);
    if (h < 0)
        return h;
    int64_t pending = take_saved(fd, h);
    if (pending)
        return pending;
    lx_sys_fn *recv = lx_net_call(NR_recvmsg);
    uint32_t done = 0;
    int64_t err = 0, left = 0;
    while (done < vlen) {
        uint64_t entry = vec + (uint64_t)done * mmsg_bytes();
        uint64_t b[6] = { (uint64_t)fd, entry, flags & ~(uint32_t)LX_MSG_WAITFORONE, 0, 0, 0 };
        int64_t r = recv(c, mem, b);
        if (r < 0) {
            err = r;
            break;
        }
        if (!lx_put_u32(entry + len_off(), (uint32_t)r)) {
            err = -L_EFAULT;
            break;
        }
        done++;
        if (flags & LX_MSG_WAITFORONE)
            flags |= LX_MSG_DONTWAIT;
        if (tsp) {
            left = end - (int64_t)rl_clock_ns();
            if (left <= 0) {
                left = 0;
                break;
            }
        }
        uint32_t got;
        if (lx_get_u32(entry + flags_off(), &got) && (got & LX_MSG_OOB))
            break;
    }
    if (err && !done)
        return err;
    if (err && err != -L_EAGAIN && err > -512)
        save(fd, h, err);
    if (tsp && done && !lx_put_timespec(tsp, left / 1000000000, left % 1000000000))
        return -L_EFAULT;
    return done;
}

lx_sys_fn *lx_netx_io_call(uint32_t nr)
{
    /// coverage:region linux/syscalls-arm64
    switch (nr) {
    case NR_sendmmsg: return sys_sendmmsg;
    case NR_recvmmsg: return sys_recvmmsg;
    default: return NULL;
    }
    /// coverage:end
}

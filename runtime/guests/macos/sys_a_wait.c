/**
 * @file sys_a_wait.c
 * @brief select and poll as xnu's sys_generic.c answers them. select: nd below 0 is EINVAL and nd past the descriptor table
 * (as xnu grows it) is cut to it, the three 32-bit-word bit sets are copied in for nd bits, every set descriptor must be open (EBADF), a timeval
 * that itimerfix refuses is EINVAL (checked first), and the sets are written back only on success. poll: more than OPEN_MAX entries,
 * or more than RLIMIT_NOFILE and FD_SETSIZE, is EINVAL; negative descriptors are skipped, closed ones answer POLLNVAL,
 * and the events map to revents as poll_callback maps the kqueue filters (POLLHUP with a read end of file, which also
 * hides POLLOUT; a socket's out-of-band byte is never POLLPRI, as on the Mac, where only select's exception set sees it). Readiness is the guest descriptor's: a socket's comes from
 * sys_a_sock.c (which knows the Darwin connection state), files are always ready, pipes and others ask the host.
 */
#include "mhost.h"
#include "mhost_a_sock.h"
#include "sys_a.h"

#include <stdlib.h>
#include <string.h>

enum {
    E_BADF = 9,
    E_NOMEM = 12,
    E_FAULT = 14,
    E_INVAL = 22,
    E_AGAIN = 35,
    POLLIN_D = 0x1,
    POLLPRI_D = 0x2,
    POLLOUT_D = 0x4,
    POLLERR_D = 0x8,
    POLLHUP_D = 0x10,
    POLLNVAL_D = 0x20,
    POLLRDNORM_D = 0x40,
    POLLRDBAND_D = 0x80,
    POLLWRBAND_D = 0x100,
    OPEN_MAX_D = 10240,
    FD_SETSIZE_D = 1024,
};

static uint32_t fd_ready(int g)
{
    mac_fd *f = &mac.fds[g];
    if (f->dtype == MAC_DTYPE_SOCKET && f->sock)
        return mac_sock_ready(f);
    if (f->kq)
        return 0;
    if (f->mem || f->host < 0 || mac_fd_vnode(f)) {
        uint32_t r = 0;
        if (f->host >= 0 && !f->mem && f->host <= 2)
            mhs_ready(f->host, MHS_KIND_OTHER, &r);
        else
            r = MHS_R | MHS_W;
        return r;
    }
    uint32_t r = 0;
    mhs_ready(f->host, f->dtype == MAC_DTYPE_PIPE ? MHS_KIND_PIPE : MHS_KIND_OTHER, &r);
    return r;
}

static int wait_host(const int *g, const uint8_t *want, int n, int64_t ms)
{
    int stack_h[64], stack_k[64];
    uint8_t stack_w[64];
    int *h = n <= 64 ? stack_h : malloc(sizeof *h * (size_t)n);
    int *k = n <= 64 ? stack_k : malloc(sizeof *k * (size_t)n);
    uint8_t *w = n <= 64 ? stack_w : malloc((size_t)n);
    if (!h || !k || !w) {
        if (h != stack_h)
            free(h);
        if (k != stack_k)
            free(k);
        if (w != stack_w)
            free(w);
        return E_NOMEM;
    }
    int m = 0;
    for (int i = 0; i < n; i++) {
        mac_fd *f = &mac.fds[g[i]];
        if (f->host < 0 || f->mem || (f->dtype == MAC_DTYPE_SOCKET && f->sock && !mac_sock_waitable(f)))
            continue;
        h[m] = f->host;
        k[m] = f->dtype == MAC_DTYPE_SOCKET ? MHS_KIND_SOCKET : MHS_KIND_OTHER;
        w[m] = want[i];
        m++;
    }
    if (ms > 50 || ms < 0)
        ms = 50;
    int64_t rc = mhs_wait(h, k, w, m, ms);
    if (h != stack_h)
        free(h);
    if (k != stack_k)
        free(k);
    if (w != stack_w)
        free(w);
    return rc < 0 ? (int)-rc : 0;
}

/** @brief The size of the process's descriptor table as xnu grows it: NDFILE 25, then NDEXTENT 50, then doubling. */
static int fd_nfiles(void)
{
    int lim = mac_nofile(), hi = 0;
    for (int i = MAC_FDS - 1; i >= 0; i--)
        if (mac.fds[i].used) {
            hi = i + 1;
            break;
        }
    int n = 25;
    while (n < hi)
        n = n < 50 ? 50 : 2 * n;
    return n > lim ? lim : n;
}

static int64_t deadline_of(int64_t ms) { return ms < 0 ? -1 : mhs_now_ms() + ms; }

static int64_t left_of(int64_t deadline)
{
    if (deadline < 0)
        return -1;
    int64_t l = deadline - mhs_now_ms();
    return l < 0 ? 0 : l;
}

static int do_select(const uint64_t a[8], uint64_t r[2])
{
    int64_t ms = -1;
    if (a[4]) {
        int64_t tv[2];
        if (!mac_copyin(tv, a[4], 16))
            return E_FAULT;
        int32_t usec = (int32_t)tv[1];
        if (tv[0] < 0 || tv[0] > 100000000 || usec < 0 || usec >= 1000000)
            return E_INVAL;
        ms = tv[0] * 1000 + (usec + 999) / 1000;
    }
    int32_t nd = (int32_t)a[0];
    if (nd < 0)
        return E_INVAL;
    int table = fd_nfiles();
    if (nd > table)
        nd = table;
    uint32_t nw = ((uint32_t)nd + 31) / 32;
    uint32_t *in = calloc(3 * (size_t)(nw ? nw : 1), 4), *out = calloc(3 * (size_t)(nw ? nw : 1), 4);
    if (!in || !out) {
        free(in);
        free(out);
        return E_AGAIN;
    }
    int err = 0;
    for (int s = 0; s < 3 && !err; s++)
        if (a[1 + s] && nw && !mac_copyin(in + s * nw, a[1 + s], 4ull * nw))
            err = E_FAULT;
    int count = 0;
    for (int s = 0; s < 3 && !err; s++)
        for (int i = 0; i < nd && !err; i++)
            if (in[s * nw + (uint32_t)i / 32] & (1u << (i % 32))) {
                if (i >= MAC_FDS || !mac.fds[i].used)
                    err = E_BADF;
                count++;
            }
    int *gl = NULL;
    uint8_t *wl = NULL;
    int ng = 0;
    if (!err && count) {
        gl = malloc(sizeof *gl * (size_t)count);
        wl = malloc((size_t)count);
        if (!gl || !wl)
            err = E_AGAIN;
        for (int i = 0; !err && i < nd; i++) {
            uint8_t w = 0;
            for (int s = 0; s < 3; s++)
                if (in[s * nw + (uint32_t)i / 32] & (1u << (i % 32)))
                    w |= s == 0 ? MHS_R : s == 1 ? MHS_W : MHS_PRI;
            if (w) {
                gl[ng] = i;
                wl[ng++] = w;
            }
        }
    }
    int64_t deadline = deadline_of(ms);
    int n = 0;
    while (!err) {
        memset(out, 0, 12ull * (nw ? nw : 1));
        n = 0;
        for (int j = 0; j < ng; j++) {
            int i = gl[j];
            uint32_t rd = fd_ready(i);
            bool sock = mac.fds[i].dtype == MAC_DTYPE_SOCKET;
            bool hit[3] = { (rd & (MHS_R | MHS_REOF | MHS_ERR)) != 0, (rd & (MHS_W | MHS_WEOF | MHS_ERR)) != 0, sock && (rd & MHS_PRI) };
            for (int s = 0; s < 3; s++)
                if ((wl[j] & (s == 0 ? MHS_R : s == 1 ? MHS_W : MHS_PRI)) && hit[s]) {
                    out[s * nw + (uint32_t)i / 32] |= 1u << (i % 32);
                    n++;
                }
        }
        int64_t left = left_of(deadline);
        if (n || left == 0)
            break;
        if (ng)
            err = wait_host(gl, wl, ng, left);
        else
            mhs_wait(NULL, NULL, NULL, 0, left < 0 || left > 50 ? 50 : left);
    }
    for (int s = 0; s < 3 && !err; s++)
        if (a[1 + s] && nw && !mac_copyout(a[1 + s], out + s * nw, 4ull * nw))
            err = E_FAULT;
    free(gl);
    free(wl);
    free(in);
    free(out);
    if (!err)
        r[0] = (uint64_t)n;
    return err;
}

static int16_t poll_revents(int fd, int16_t ev, int *gfd, uint8_t *want)
{
    *gfd = -1;
    if (fd < 0)
        return 0;
    uint8_t w = 0;
    if (ev & (POLLIN_D | POLLRDNORM_D | POLLPRI_D | POLLRDBAND_D | POLLHUP_D))
        w |= MHS_R | ((ev & (POLLPRI_D | POLLRDBAND_D)) ? MHS_PRI : 0);
    if (ev & (POLLOUT_D | POLLWRBAND_D))
        w |= MHS_W;
    *want = w;
    if (!w)
        return 0;
    if (fd >= MAC_FDS || !mac.fds[fd].used)
        return POLLNVAL_D;
    *gfd = fd;
    uint32_t rd = fd_ready(fd);
    bool sock = mac.fds[fd].dtype == MAC_DTYPE_SOCKET;
    int16_t rev = 0;
    if (w & MHS_R) {
        bool eof = (rd & MHS_REOF) != 0;
        if (eof)
            rev |= POLLHUP_D;
        if (eof)
            rev |= ev & (POLLIN_D | POLLRDNORM_D | POLLPRI_D | POLLRDBAND_D);
        else if (rd & (MHS_R | MHS_PRI)) {
            int16_t mask = (rd & MHS_R) ? (POLLIN_D | POLLRDNORM_D) : 0;
            if ((ev & (POLLPRI_D | POLLRDBAND_D)) && !sock && (rd & MHS_R))
                mask |= POLLPRI_D | POLLRDBAND_D;
            rev |= ev & mask;
        }
        if (rd & MHS_ERR)
            rev |= ev & (POLLIN_D | POLLRDNORM_D);
    }
    if (w & MHS_W) {
        bool eof = (rd & MHS_WEOF) != 0;
        if (eof)
            rev |= POLLHUP_D;
        else if (rd & MHS_W)
            rev |= ev & (POLLOUT_D | POLLWRBAND_D);
    }
    if (rev & POLLHUP_D)
        rev &= ~(POLLOUT_D | POLLWRBAND_D);
    return rev;
}

static int do_poll(const uint64_t a[8], uint64_t r[2])
{
    uint32_t nfds = (uint32_t)a[1];
    int32_t timeout = (int32_t)a[2];
    uint64_t nofile = mac_rlimit_cur(8);
    mh_identity id;
    bool root = mh_ids(&id) == 0 && id.euid == 0;
    if (nfds > OPEN_MAX_D || (nfds > nofile && (!root || nfds > FD_SETSIZE_D)))
        return E_INVAL;
    uint8_t *p = malloc(8 * (size_t)(nfds ? nfds : 1));
    int *gl = malloc(sizeof *gl * (size_t)(nfds ? nfds : 1));
    uint8_t *wl = malloc(nfds ? nfds : 1);
    if (!p || !gl || !wl) {
        free(p);
        free(gl);
        free(wl);
        return E_AGAIN;
    }
    int err = 0;
    if (nfds && !mac_copyin(p, a[0], 8ull * nfds))
        err = E_FAULT;
    int64_t deadline = deadline_of(timeout == -1 ? -1 : timeout < 0 ? 0 : timeout);
    uint32_t n = 0;
    while (!err) {
        n = 0;
        int ng = 0;
        bool nval = false;
        for (uint32_t i = 0; i < nfds; i++) {
            int32_t fd;
            int16_t ev;
            memcpy(&fd, p + 8 * i, 4);
            memcpy(&ev, p + 8 * i + 4, 2);
            int g;
            uint8_t w = 0;
            int16_t rev = poll_revents(fd, ev, &g, &w);
            memcpy(p + 8 * i + 6, &rev, 2);
            if (rev == POLLNVAL_D)
                nval = true;
            if (rev)
                n++;
            if (g >= 0 && w) {
                gl[ng] = g;
                wl[ng++] = w;
            }
        }
        int64_t left = left_of(deadline);
        if (n || nval || left == 0)
            break;
        if (ng)
            err = wait_host(gl, wl, ng, left);
        else
            mhs_wait(NULL, NULL, NULL, 0, left < 0 || left > 50 ? 50 : left);
    }
    if (!err && nfds && !mac_copyout(a[0], p, 8ull * nfds))
        err = E_FAULT;
    free(p);
    free(gl);
    free(wl);
    if (!err)
        r[0] = n;
    return err;
}

int mac_sys_a_wait(uint32_t nr, const uint64_t a[8], uint64_t r[2])
{
    r[0] = 0;
    return nr == 93 ? do_select(a, r) : do_poll(a, r);
}
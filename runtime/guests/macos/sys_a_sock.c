/**
 * @file sys_a_sock.c
 * @brief The socket calls as xnu's uipc_syscalls.c, uipc_socket.c, uipc_usrreq.c and the inet protocols answer them:
 * socket, socketpair, bind, connect, listen, accept, getsockname, getpeername, setsockopt, getsockopt, shutdown,
 * sendto, sendmsg, recvfrom and recvmsg, over the host's sockets (mhost_a_sock.h). Darwin's layouts in and out
 * (sockaddrs led by sa_len, the 48-byte msghdr, 12-byte cmsghdr aligned to 4, SCM_RIGHTS between guest and host
 * descriptors) and the kernel's order of checks. What the host keeps differently the layer keeps itself, per socket
 * (struct mac_sock, shared by duplicated descriptors): the connection state xnu checks before the protocol (ENOTCONN,
 * EISCONN, EDESTADDRREQ, EPIPE), the option bits and values getsockopt reports (buffer sizes and low-water marks with
 * Darwin's defaults, which also bound a datagram's size, linger in ticks, time-outs), and an AF_UNIX socket's bound
 * address as the guest gave it.
 */
#include "mhost.h"
#include "mhost_a_sock.h"
#include "sys_a.h"

#include <stdlib.h>
#include <string.h>

enum {
    E_PERM = 1,
    E_NOENT = 2,
    E_BADF = 9,
    E_NOMEM = 12,
    E_FAULT = 14,
    E_INVAL = 22,
    E_MFILE = 24,
    E_PIPE = 32,
    E_DOM = 33,
    E_INPROGRESS = 36,
    E_ALREADY = 37,
    E_NOTSOCK = 38,
    E_DESTADDRREQ = 39,
    E_MSGSIZE = 40,
    E_PROTOTYPE = 41,
    E_NOPROTOOPT = 42,
    E_PROTONOSUPPORT = 43,
    E_AFNOSUPPORT = 47,
    E_ADDRNOTAVAIL = 49,
    E_ISCONN = 56,
    E_NOTCONN = 57,
    E_CONNREFUSED = 61,
    E_NAMETOOLONG = 63,
    E_OPNOTSUPP = 102,
    UIO_MAXIOV = 1024,
    MAX_PASS = 253,
};

enum {
    AF_UNIX_D = 1,
    AF_INET_D = 2,
    AF_INET6_D = 30,
    T_STREAM = 1,
    T_DGRAM = 2,
    T_RAW = 3,
    SOL = 0xffff,
    P_IP = 0,
    P_TCP = 6,
    P_IPV6 = 41,
    M_OOB = 1,
    M_PEEK = 2,
    M_EOR = 8,
    M_CTRUNC = 0x20,
    M_NOSIGNAL = 0x80000,
};

enum {
    ST_CONNECTED = 1,
    ST_CONNECTING = 2,
    ST_LISTEN = 4,
    ST_CANTSEND = 8,
    ST_CANTRCV = 16,
    ST_BOUND = 32,
};

enum {
    SO_DEBUG_D = 0x1,
    SO_ACCEPTCONN_D = 0x2,
    SO_REUSEADDR_D = 0x4,
    SO_KEEPALIVE_D = 0x8,
    SO_DONTROUTE_D = 0x10,
    SO_BROADCAST_D = 0x20,
    SO_LINGER_D = 0x80,
    SO_OOBINLINE_D = 0x100,
    SO_REUSEPORT_D = 0x200,
    SO_SNDBUF_D = 0x1001,
    SO_RCVBUF_D = 0x1002,
    SO_SNDLOWAT_D = 0x1003,
    SO_RCVLOWAT_D = 0x1004,
    SO_SNDTIMEO_D = 0x1005,
    SO_RCVTIMEO_D = 0x1006,
    SO_ERROR_D = 0x1007,
    SO_TYPE_D = 0x1008,
    SO_LABEL_D = 0x1010,
    SO_PEERLABEL_D = 0x1011,
    SO_NREAD_D = 0x1020,
    SO_NKE_D = 0x1021,
    SO_NOSIGPIPE_D = 0x1022,
    SO_NOADDRERR_D = 0x1023,
    SO_NWRITE_D = 0x1024,
    SO_LINGER_SEC_D = 0x1080,
    SO_RANDOMPORT_D = 0x1082,
    SO_TRAFFIC_CLASS_D = 0x1086,
    SO_DEFUNCTOK_D = 0x1100,
    SO_ISDEFUNCT_D = 0x1101,
    SO_NUMRCVPKT_D = 0x1112,
    SO_NET_SERVICE_TYPE_D = 0x1116,
    SOF_NOSIGPIPE = 1,
    SOF_NOADDRAVAIL = 2,
    TF_NOOPT = 0x8,
    TF_NOPUSH = 0x1000,
    HZ = 100,
};

/** @brief A Darwin socket's state the host does not keep the same way (see the file comment). */
struct mac_sock {
    int refs;
    int domain;
    int type;
    int proto;
    uint32_t state;
    uint32_t options;
    uint32_t flags;
    uint32_t tcpflags;
    int32_t snd_hiwat;
    int32_t rcv_hiwat;
    int32_t snd_lowat;
    int32_t rcv_lowat;
    int32_t linger;
    int64_t timeo[2][2];
    int32_t tclass;
    int32_t svctype;
    int32_t keepidle;
    int32_t keepintvl;
    int32_t keepcnt;
    int32_t conntimeo;
    int32_t notsent_lowat;
    int32_t hops6;
    uint32_t name_len;
    uint8_t name[256];
    char path[1024];
};

typedef struct gaddr {
    uint32_t len;
    uint8_t b[256];
} gaddr;

static uint32_t rd32(const uint8_t *p)
{
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}

static uint64_t rd64(const uint8_t *p)
{
    uint64_t v;
    memcpy(&v, p, 8);
    return v;
}

static void wr32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }

static bool connreq(const mac_sock *s) { return s->type == T_STREAM || s->type == 5; }

static mac_sock *sock_new(int domain, int type, int proto)
{
    mac_sock *s = calloc(1, sizeof *s);
    if (!s)
        return NULL;
    s->refs = 1;
    s->domain = domain;
    s->type = type;
    s->proto = proto;
    if (domain == AF_UNIX_D) {
        s->snd_hiwat = type == T_DGRAM ? 2048 : 8192;
        s->rcv_hiwat = type == T_DGRAM ? 4096 : 8192;
    } else if (type == T_STREAM) {
        s->snd_hiwat = s->rcv_hiwat = 131072;
    } else if (type == T_DGRAM) {
        s->snd_hiwat = 9216;
        s->rcv_hiwat = 786896;
    } else {
        s->snd_hiwat = s->rcv_hiwat = 8192;
    }
    s->snd_lowat = domain == AF_UNIX_D && type == T_DGRAM ? 1 : 2048;
    s->rcv_lowat = 1;
    s->keepidle = 7200;
    s->keepintvl = 75;
    s->keepcnt = 8;
    s->conntimeo = 75;
    s->hops6 = -1;
    return s;
}

void mac_sock_hold(mac_fd *f)
{
    if (f->sock)
        f->sock->refs++;
}

void mac_sock_close(mac_fd *f)
{
    if (f->host >= 0)
        mhs_close(f->host);
    f->host = -1;
    if (f->sock && --f->sock->refs <= 0)
        free(f->sock);
    f->sock = NULL;
    f->used = false;
}

static int sock_of(uint64_t fd, mac_fd **out)
{
    uint32_t g = (uint32_t)fd;
    if (g >= MAC_FDS || !mac.fds[g].used)
        return E_BADF;
    mac_fd *f = &mac.fds[g];
    if (f->dtype != MAC_DTYPE_SOCKET || !f->sock)
        return E_NOTSOCK;
    *out = f;
    return 0;
}

static void refresh(mac_fd *f)
{
    mac_sock *s = f->sock;
    if (!(s->state & ST_CONNECTING))
        return;
    mhs_addr a;
    if (mhs_name(f->host, true, &a) == 0) {
        s->state = (s->state & ~(uint32_t)ST_CONNECTING) | ST_CONNECTED;
        return;
    }
    uint32_t r = 0;
    mhs_ready(f->host, MHS_KIND_SOCKET, &r);
    if (r & (MHS_W | MHS_ERR | MHS_WEOF))
        s->state &= ~(uint32_t)ST_CONNECTING;
}

/** @brief The host's read and write end-of-file of a connected stream socket, as xnu's SS_CANTRCVMORE/SENDMORE. */
static uint32_t eff_state(mac_fd *f)
{
    mac_sock *s = f->sock;
    uint32_t st = s->state;
    if (connreq(s) && (st & ST_CONNECTED)) {
        uint32_t r = 0;
        mhs_ready(f->host, MHS_KIND_SOCKET, &r);
        if (r & MHS_REOF)
            st |= ST_CANTRCV;
        if ((r & MHS_WEOF) && s->domain == AF_UNIX_D)
            st |= ST_CANTSEND;
    }
    return st;
}

uint32_t mac_sock_ready(mac_fd *f)
{
    mac_sock *s = f->sock;
    refresh(f);
    uint32_t r = 0;
    if (connreq(s) && !(s->state & (ST_CONNECTED | ST_CONNECTING | ST_LISTEN)))
        r = 0;
    else
        mhs_ready(f->host, MHS_KIND_SOCKET, &r);
    if (s->state & ST_LISTEN)
        r &= MHS_R | MHS_ERR;
    else if (connreq(s) && (s->state & ST_CONNECTING))
        r &= MHS_ERR | MHS_W | MHS_WEOF;
    if (s->state & ST_CANTSEND)
        r |= MHS_WEOF;
    if (s->state & ST_CANTRCV)
        r |= MHS_REOF;
    return r;
}

bool mac_sock_waitable(mac_fd *f)
{
    mac_sock *s = f->sock;
    return !(connreq(s) && !(s->state & (ST_CONNECTED | ST_CONNECTING | ST_LISTEN)));
}

static int proto_check(int dom, int type, int proto)
{
    static const int16_t rows[][3] = {
        { 2, 2, 17 }, { 2, 1, 6 }, { 2, 3, 255 }, { 2, 3, 1 }, { 2, 2, 1 }, { 2, 3, 2 }, { 2, 3, 47 }, { 2, 3, 51 }, { 2, 3, 50 },
        { 2, 3, 4 }, { 2, 3, 41 }, { 2, 3, 0 }, { 30, 0, 41 }, { 30, 2, 17 }, { 30, 1, 6 }, { 30, 3, 255 }, { 30, 3, 58 },
        { 30, 2, 58 }, { 30, 3, 60 }, { 30, 3, 43 }, { 30, 3, 44 }, { 30, 3, 51 }, { 30, 3, 50 }, { 30, 3, 4 }, { 30, 3, 41 },
        { 30, 3, 0 }, { 1, 1, 0 }, { 1, 2, 0 },
    };
    size_t n = sizeof rows / sizeof rows[0];
    if (dom != AF_UNIX_D && dom != AF_INET_D && dom != AF_INET6_D)
        return E_AFNOSUPPORT;
    if (proto != 0) {
        bool any = false;
        for (size_t i = 0; i < n; i++) {
            if (rows[i][0] != dom)
                continue;
            if (rows[i][1] == type && rows[i][2] == proto)
                return 0;
            if (rows[i][2] == proto)
                any = true;
        }
        if (type == T_RAW && dom != AF_UNIX_D)
            return 0;
        return any ? E_PROTOTYPE : E_PROTONOSUPPORT;
    }
    for (size_t i = 0; i < n; i++)
        if (rows[i][0] == dom && rows[i][1] != 0 && rows[i][1] == type)
            return 0;
    return E_PROTONOSUPPORT;
}

static void post_sigpipe(const mac_sock *s, int flags)
{
    if ((s->flags & SOF_NOSIGPIPE) || (flags & M_NOSIGNAL))
        return;
    const uint64_t a[8] = { mh_pid(), 13, 1, 0, 0, 0, 0, 0 };
    uint64_t r[2];
    mac_signal_call(NULL, 37, a, r);
}

static int get_addr(const mac_sock *s, uint64_t at, uint64_t len64, bool translate, gaddr *g)
{
    uint32_t len = (uint32_t)len64;
    if (len > 128) {
        if (len > 255)
            return E_NAMETOOLONG;
    } else if (!at) {
        return E_INVAL;
    }
    if (len < 2)
        return E_INVAL;
    memset(g, 0, sizeof *g);
    if (!mac_copyin(g->b, at, len))
        return E_FAULT;
    if (translate && g->b[1] == 0 && s->domain == AF_INET_D && len == 16)
        g->b[1] = AF_INET_D;
    g->b[0] = (uint8_t)len;
    g->len = len;
    return 0;
}

enum { OP_BIND, OP_CONNECT, OP_SEND };

static int unix_path(const gaddr *g, mhs_addr *out)
{
    if (g->b[1] != 0 && g->b[1] != AF_UNIX_D)
        return E_AFNOSUPPORT;
    int namelen = (int)g->len - 2;
    if (namelen <= 0 || namelen >= 255)
        return E_INVAL;
    char path[256];
    memcpy(path, g->b + 2, (size_t)namelen);
    path[namelen] = 0;
    if (!path[0])
        return E_NOENT;
    char hp[1024];
    const char *h = mac_host_path(path, hp, sizeof hp);
    memset(out, 0, sizeof *out);
    out->family = AF_UNIX_D;
    if (strlen(h) >= sizeof out->path)
        return E_NAMETOOLONG;
    memcpy(out->path, h, strlen(h) + 1);
    return 0;
}

static bool v4_multicast(const uint8_t *a) { return (a[0] & 0xf0) == 0xe0 || (a[0] == 255 && a[1] == 255 && a[2] == 255 && a[3] == 255); }

static int inet_addr_of(const mac_sock *s, const gaddr *g, int op, mhs_addr *out)
{
    bool v6 = s->domain == AF_INET6_D;
    int fam = g->b[1], want = v6 ? AF_INET6_D : AF_INET_D;
    uint32_t size = v6 ? 28 : 16;
    memset(out, 0, sizeof *out);
    if (op == OP_BIND) {
        if (s->type == T_STREAM) {
            if (fam != 0 && fam != want)
                return E_AFNOSUPPORT;
            if (!v6 && fam == AF_INET_D && v4_multicast(g->b + 4))
                return E_AFNOSUPPORT;
            if (v6 && g->b[8] == 0xff)
                return E_AFNOSUPPORT;
        } else if (fam != 0 && fam != AF_INET_D && fam != AF_INET6_D) {
            return E_AFNOSUPPORT;
        }
        if (g->len != size)
            return E_INVAL;
        if (fam != 0 && fam != want)
            return E_INVAL;
    } else if (op == OP_CONNECT) {
        if (g->len != size)
            return E_INVAL;
        if (fam != want)
            return E_AFNOSUPPORT;
        if (g->b[2] == 0 && g->b[3] == 0)
            return E_ADDRNOTAVAIL;
    } else if (fam != 0 && fam != want) {
        return E_AFNOSUPPORT;
    }
    out->family = want;
    memcpy(out->port, g->b + 2, 2);
    if (v6) {
        out->flow = rd32(g->b + 4);
        memcpy(out->addr, g->b + 8, 16);
        out->scope = rd32(g->b + 24);
    } else {
        memcpy(out->addr, g->b + 4, 4);
    }
    return 0;
}

static uint32_t noname(uint8_t out[256])
{
    memset(out, 0, 16);
    out[0] = 16;
    out[1] = AF_UNIX_D;
    return 16;
}

static uint32_t put_addr(const mac_sock *s, const mhs_addr *a, uint8_t out[256])
{
    memset(out, 0, 256);
    if (a->family == AF_INET_D) {
        out[0] = 16;
        out[1] = AF_INET_D;
        memcpy(out + 2, a->port, 2);
        memcpy(out + 4, a->addr, 4);
        return 16;
    }
    if (a->family == AF_INET6_D) {
        out[0] = 28;
        out[1] = AF_INET6_D;
        memcpy(out + 2, a->port, 2);
        wr32(out + 4, a->flow);
        memcpy(out + 8, a->addr, 16);
        wr32(out + 24, a->scope);
        return 28;
    }
    if (a->family == AF_UNIX_D && a->path[0]) {
        if (s && s->name_len && strcmp(s->path, a->path) == 0) {
            memcpy(out, s->name, s->name_len);
            return s->name_len;
        }
        for (int i = 0; i < MAC_FDS; i++) {
            const mac_fd *f = &mac.fds[i];
            if (f->used && f->dtype == MAC_DTYPE_SOCKET && f->sock && f->sock->name_len && strcmp(f->sock->path, a->path) == 0) {
                memcpy(out, f->sock->name, f->sock->name_len);
                return f->sock->name_len;
            }
        }
        size_t n = strlen(a->path);
        if (n > 252)
            n = 252;
        uint32_t len = n + 3 > 106 ? (uint32_t)(n + 3) : 106;
        out[0] = (uint8_t)len;
        out[1] = AF_UNIX_D;
        memcpy(out + 2, a->path, n);
        return len;
    }
    if (a->family == AF_UNIX_D || (s && s->domain == AF_UNIX_D))
        return noname(out);
    return 0;
}

static int copy_name(uint64_t at, uint64_t alen, uint32_t len, const uint8_t *sa, uint32_t sa_len)
{
    uint32_t n = len < sa_len ? len : sa_len;
    if (n && !mac_copyout(at, sa, n))
        return E_FAULT;
    return mac_copyout(alen, &sa_len, 4) ? 0 : E_FAULT;
}

static int do_socket(int domain, int type, int proto, uint64_t r[2])
{
    int g = mac_fd_alloc(0);
    if (g < 0)
        return E_MFILE;
    int err = proto_check(domain, type, proto);
    int64_t h = err ? 0 : mhs_socket(domain, type, proto);
    mac_sock *s = NULL;
    if (!err && h < 0)
        err = (int)-h;
    if (!err && !(s = sock_new(domain, type, proto))) {
        mhs_close((int)h);
        err = E_NOMEM;
    }
    if (err) {
        mac.fds[g].used = false;
        return err;
    }
    mac.fds[g].host = (int)h;
    mac.fds[g].dtype = MAC_DTYPE_SOCKET;
    mac.fds[g].sock = s;
    r[0] = (uint64_t)g;
    return 0;
}

static int do_socketpair(int domain, int type, int proto, uint64_t rsv)
{
    int err = proto_check(domain, type, proto);
    if (err)
        return err;
    int a = mac_fd_alloc(0);
    if (a < 0)
        return E_MFILE;
    int b = mac_fd_alloc(a + 1);
    if (b < 0) {
        mac.fds[a].used = false;
        return E_MFILE;
    }
    if (domain != AF_UNIX_D) {
        mac.fds[a].used = mac.fds[b].used = false;
        return E_OPNOTSUPP;
    }
    int h[2];
    int64_t rc = mhs_socketpair(type, h);
    mac_sock *sa = rc == 0 ? sock_new(domain, type, proto) : NULL, *sb = sa ? sock_new(domain, type, proto) : NULL;
    if (rc == 0 && !sb) {
        free(sa);
        mhs_close(h[0]);
        mhs_close(h[1]);
        rc = -E_NOMEM;
    }
    if (rc < 0) {
        mac.fds[a].used = mac.fds[b].used = false;
        return (int)-rc;
    }
    sa->state = sb->state = ST_CONNECTED;
    int32_t sv[2] = { a, b };
    mac.fds[a].host = h[0];
    mac.fds[b].host = h[1];
    mac.fds[a].dtype = mac.fds[b].dtype = MAC_DTYPE_SOCKET;
    mac.fds[a].sock = sa;
    mac.fds[b].sock = sb;
    if (!mac_copyout(rsv, sv, 8)) {
        mac_sock_close(&mac.fds[a]);
        mac_sock_close(&mac.fds[b]);
        return E_FAULT;
    }
    return 0;
}

static int do_bind(uint64_t fd, uint64_t at, uint64_t len)
{
    mac_fd *f;
    int err = sock_of(fd, &f);
    if (err)
        return err;
    mac_sock *s = f->sock;
    if (!at)
        return E_DESTADDRREQ;
    gaddr g;
    if ((err = get_addr(s, at, len, true, &g)))
        return err;
    mhs_addr a;
    if (s->domain == AF_UNIX_D) {
        if (g.b[1] != 0 && g.b[1] != AF_UNIX_D)
            return E_AFNOSUPPORT;
        if (s->name_len)
            return E_INVAL;
        if ((s->state & (ST_CANTRCV | ST_CANTSEND)) == (ST_CANTRCV | ST_CANTSEND))
            return E_INVAL;
        if ((err = unix_path(&g, &a)))
            return err;
    } else if ((err = inet_addr_of(s, &g, OP_BIND, &a))) {
        return err;
    }
    int64_t rc = mhs_bind(f->host, &a);
    if (rc < 0)
        return (int)-rc;
    s->state |= ST_BOUND;
    if (s->domain == AF_UNIX_D) {
        memcpy(s->name, g.b, g.len);
        s->name_len = g.len;
        memcpy(s->path, a.path, sizeof s->path);
    }
    return 0;
}

static bool is_socket_path(const char *path)
{
    mh_file st;
    return mh_stat(MH_CWD, path, false, &st) != 0 || (st.mode & 0170000) == 0140000;
}

static int do_connect(uint64_t fd, uint64_t at, uint64_t len)
{
    mac_fd *f;
    int err = sock_of(fd, &f);
    if (err)
        return err;
    mac_sock *s = f->sock;
    gaddr g;
    if ((err = get_addr(s, at, len, s->type != T_DGRAM, &g)))
        return err;
    refresh(f);
    if (s->state & ST_CONNECTING)
        return E_ALREADY;
    if (s->state & ST_LISTEN)
        return E_OPNOTSUPP;
    if (connreq(s) && (s->state & ST_CONNECTED))
        return E_ISCONN;
    if (!connreq(s) && (s->state & ST_CONNECTED)) {
        mhs_disconnect(f->host);
        s->state &= ~(uint32_t)ST_CONNECTED;
    }
    mhs_addr a;
    if (s->domain == AF_UNIX_D)
        err = unix_path(&g, &a);
    else
        err = inet_addr_of(s, &g, OP_CONNECT, &a);
    if (err)
        return err;
    int64_t rc = mhs_connect(f->host, &a);
    if (rc == -E_INPROGRESS) {
        s->state |= ST_CONNECTING;
        return E_INPROGRESS;
    }
    if (rc == -E_CONNREFUSED && s->domain == AF_UNIX_D && !is_socket_path(a.path))
        return E_NOTSOCK;
    if (rc < 0)
        return (int)-rc;
    s->state |= ST_CONNECTED | ST_BOUND;
    return 0;
}

static int do_listen(uint64_t fd, int backlog)
{
    mac_fd *f;
    int err = sock_of(fd, &f);
    if (err)
        return err;
    mac_sock *s = f->sock;
    if (!connreq(s))
        return E_OPNOTSUPP;
    refresh(f);
    if (s->state & (ST_CONNECTED | ST_CONNECTING))
        return E_INVAL;
    if (s->domain == AF_UNIX_D && !s->name_len)
        return E_INVAL;
    if (backlog < 0 || backlog > 128)
        backlog = 128;
    int64_t rc = mhs_listen(f->host, backlog);
    if (rc < 0)
        return (int)-rc;
    s->state |= ST_LISTEN | ST_BOUND;
    s->options |= SO_ACCEPTCONN_D;
    return 0;
}

static int do_accept(uint64_t fd, uint64_t name, uint64_t alen, uint64_t r[2])
{
    uint32_t namelen = 0;
    if (name && !mac_copyin(&namelen, alen, 4))
        return E_FAULT;
    mac_fd *f;
    int err = sock_of(fd, &f);
    if (err)
        return err;
    mac_sock *s = f->sock;
    if (!(s->state & ST_LISTEN))
        return connreq(s) ? E_INVAL : E_OPNOTSUPP;
    mhs_addr peer;
    int64_t h = mhs_accept(f->host, &peer);
    if (h < 0)
        return (int)-h;
    int g = mac_fd_alloc(0);
    mac_sock *n = g >= 0 ? malloc(sizeof *n) : NULL;
    if (!n) {
        if (g >= 0)
            mac.fds[g].used = false;
        mhs_close((int)h);
        return g < 0 ? E_MFILE : E_NOMEM;
    }
    *n = *s;
    n->refs = 1;
    n->state = ST_CONNECTED | ST_BOUND;
    n->options &= ~(uint32_t)SO_ACCEPTCONN_D;
    mac.fds[g].host = (int)h;
    mac.fds[g].dtype = MAC_DTYPE_SOCKET;
    mac.fds[g].sock = n;
    r[0] = (uint64_t)g;
    if (name) {
        uint8_t sa[256];
        uint32_t sl = put_addr(NULL, &peer, sa);
        if (s->domain == AF_UNIX_D && !peer.path[0])
            sl = noname(sa);
        return copy_name(name, alen, namelen, sa, sl);
    }
    return 0;
}

static int do_name(bool peer, uint64_t fd, uint64_t at, uint64_t alen)
{
    mac_fd *f;
    int err = sock_of(fd, &f);
    if (err)
        return err;
    mac_sock *s = f->sock;
    uint32_t len;
    if (peer) {
        refresh(f);
        uint32_t st = eff_state(f);
        if ((st & (ST_CANTRCV | ST_CANTSEND)) == (ST_CANTRCV | ST_CANTSEND))
            return E_INVAL;
        if (!(st & ST_CONNECTED))
            return E_NOTCONN;
    }
    if (!mac_copyin(&len, alen, 4))
        return E_FAULT;
    uint8_t sa[256];
    uint32_t sl;
    if (!peer && s->domain == AF_UNIX_D && s->name_len) {
        memcpy(sa, s->name, s->name_len);
        sl = s->name_len;
    } else {
        mhs_addr a;
        int64_t rc = mhs_name(f->host, peer, &a);
        if (rc < 0 && s->domain != AF_UNIX_D)
            return (int)-rc;
        if (rc < 0 || (s->domain == AF_UNIX_D && a.family != AF_UNIX_D))
            sl = noname(sa);
        else
            sl = put_addr(peer ? NULL : s, &a, sa);
    }
    return copy_name(at, alen, len, sa, sl);
}

static int do_shutdown(uint64_t fd, int how)
{
    mac_fd *f;
    int err = sock_of(fd, &f);
    if (err)
        return err;
    mac_sock *s = f->sock;
    if (how < 0 || how > 2)
        return E_INVAL;
    refresh(f);
    if (!(s->state & (ST_CONNECTED | ST_CONNECTING)))
        return E_NOTCONN;
    uint32_t st = eff_state(f);
    if (how != 1 && (st & ST_CANTRCV))
        return E_NOTCONN;
    if (how != 0 && (st & ST_CANTSEND))
        return E_NOTCONN;
    int64_t rc = mhs_shutdown(f->host, how);
    if (rc < 0 && rc != -E_NOTCONN)
        return (int)-rc;
    if (how != 1)
        s->state |= ST_CANTRCV;
    if (how != 0)
        s->state |= ST_CANTSEND;
    return 0;
}

static int copyin_int(uint64_t val, uint64_t size, int32_t *v)
{
    if ((uint32_t)size < 4)
        return E_INVAL;
    return mac_copyin(v, val, 4) ? 0 : E_FAULT;
}

static int set_socket_level(mac_fd *f, uint32_t name, uint64_t val, uint64_t size)
{
    mac_sock *s = f->sock;
    int32_t v = 0;
    int err;
    switch (name) {
    case SO_LINGER_D:
    case SO_LINGER_SEC_D: {
        int32_t l[2];
        if ((uint32_t)size < 8)
            return E_INVAL;
        if (!mac_copyin(l, val, 8))
            return E_FAULT;
        s->linger = name == SO_LINGER_D ? (int16_t)l[1] : (int16_t)((int64_t)l[1] * HZ);
        if (l[0])
            s->options |= SO_LINGER_D;
        else
            s->options &= ~(uint32_t)SO_LINGER_D;
        int secs = s->linger <= 0 ? 0 : (s->linger + HZ - 1) / HZ;
        mhs_setlinger(f->host, l[0] != 0, secs);
        return 0;
    }
    case SO_DEBUG_D:
    case SO_KEEPALIVE_D:
    case SO_DONTROUTE_D:
    case 0x40:
    case SO_BROADCAST_D:
    case SO_REUSEADDR_D:
    case SO_REUSEPORT_D:
    case SO_OOBINLINE_D:
    case 0x400:
    case 0x800:
    case 0x40000:
    case 0x2000:
    case 0x4000:
    case 0x8000:
    case 0x10000:
    case 0x20000: {
        if ((err = copyin_int(val, size, &v)))
            return err;
        if (v)
            s->options |= name;
        else
            s->options &= ~name;
        static const struct {
            uint32_t name;
            int opt;
        } host[] = { { SO_KEEPALIVE_D, MHS_OPT_KEEPALIVE }, { SO_DONTROUTE_D, MHS_OPT_DONTROUTE }, { SO_BROADCAST_D, MHS_OPT_BROADCAST },
                     { SO_REUSEADDR_D, MHS_OPT_REUSEADDR }, { SO_REUSEPORT_D, MHS_OPT_REUSEPORT }, { SO_OOBINLINE_D, MHS_OPT_OOBINLINE } };
        for (size_t i = 0; i < sizeof host / sizeof host[0]; i++)
            if (host[i].name == name)
                mhs_setint(f->host, host[i].opt, v != 0);
        return 0;
    }
    case SO_SNDBUF_D:
    case SO_RCVBUF_D:
    case SO_SNDLOWAT_D:
    case SO_RCVLOWAT_D:
        if ((err = copyin_int(val, size, &v)))
            return err;
        if (v < 1)
            return E_INVAL;
        if (name == SO_SNDBUF_D) {
            s->snd_hiwat = v;
            mhs_setint(f->host, MHS_OPT_SNDBUF, v);
        } else if (name == SO_RCVBUF_D) {
            s->rcv_hiwat = v;
            mhs_setint(f->host, MHS_OPT_RCVBUF, v);
        } else if (name == SO_SNDLOWAT_D) {
            s->snd_lowat = v > s->snd_hiwat ? s->snd_hiwat : v;
        } else {
            s->rcv_lowat = v > s->rcv_hiwat ? s->rcv_hiwat : v;
            mhs_setint(f->host, MHS_OPT_RCVLOWAT, s->rcv_lowat);
        }
        return 0;
    case SO_SNDTIMEO_D:
    case SO_RCVTIMEO_D: {
        int64_t tv[2];
        if ((uint32_t)size < 16)
            return E_INVAL;
        if (!mac_copyin(tv, val, 16))
            return E_FAULT;
        if (tv[0] < 0 || tv[1] < 0 || tv[1] >= 1000000)
            return E_DOM;
        int k = name == SO_RCVTIMEO_D;
        s->timeo[k][0] = tv[0];
        s->timeo[k][1] = tv[1];
        int64_t us = tv[0] > 1000000000 ? INT64_MAX / 2 : tv[0] * 1000000 + tv[1];
        mhs_settimeo(f->host, k == 0, us);
        return 0;
    }
    case SO_NOSIGPIPE_D:
    case SO_NOADDRERR_D: {
        if ((err = copyin_int(val, size, &v)))
            return err;
        uint32_t bit = name == SO_NOSIGPIPE_D ? SOF_NOSIGPIPE : SOF_NOADDRAVAIL;
        if (v)
            s->flags |= bit;
        else
            s->flags &= ~bit;
        return 0;
    }
    case SO_TRAFFIC_CLASS_D:
        if ((err = copyin_int(val, size, &v)))
            return err;
        s->tclass = v;
        return 0;
    case SO_NET_SERVICE_TYPE_D:
        if ((err = copyin_int(val, size, &v)))
            return err;
        if (v < 0 || v > 8)
            return E_INVAL;
        s->svctype = v;
        return 0;
    case SO_RANDOMPORT_D:
    case SO_DEFUNCTOK_D:
        return copyin_int(val, size, &v);
    default:
        return E_NOPROTOOPT;
    }
}

static int int_opt(int level, uint32_t name)
{
    if (level == P_IP) {
        switch (name) {
        case 3: return MHS_OPT_IP_TOS;
        case 4: return MHS_OPT_IP_TTL;
        case 10: return MHS_OPT_IP_MULTICAST_TTL;
        case 11: return MHS_OPT_IP_MULTICAST_LOOP;
        default: return -1;
        }
    }
    if (level == P_IPV6) {
        switch (name) {
        case 27: return MHS_OPT_V6ONLY;
        case 4: return MHS_OPT_IPV6_UNICAST_HOPS;
        case 10: return MHS_OPT_IPV6_MULTICAST_HOPS;
        case 11: return MHS_OPT_IPV6_MULTICAST_LOOP;
        case 36: return MHS_OPT_IPV6_TCLASS;
        default: return -1;
        }
    }
    return -1;
}

static int ip_level(const mac_sock *s, uint32_t level)
{
    if (s->domain == AF_INET6_D)
        return level == P_IPV6 ? P_IPV6 : -1;
    return level == P_IP ? P_IP : -1;
}

static int set_proto_level(mac_fd *f, uint32_t level, uint32_t name, uint64_t val, uint64_t size)
{
    mac_sock *s = f->sock;
    int32_t v = 0;
    int err;
    if (s->domain == AF_UNIX_D)
        return E_OPNOTSUPP;
    if (s->type == T_STREAM && level == P_TCP) {
        switch (name) {
        case 1:
            if ((err = copyin_int(val, size, &v)))
                return err;
            mhs_setint(f->host, MHS_OPT_TCP_NODELAY, v != 0);
            return 0;
        case 2: {
            if ((err = copyin_int(val, size, &v)))
                return err;
            int64_t rc = mhs_setint(f->host, MHS_OPT_TCP_MAXSEG, v);
            return rc < 0 ? (int)-rc : 0;
        }
        case 4:
        case 8:
            if ((err = copyin_int(val, size, &v)))
                return err;
            if (v)
                s->tcpflags |= name == 4 ? TF_NOPUSH : TF_NOOPT;
            else
                s->tcpflags &= ~(uint32_t)(name == 4 ? TF_NOPUSH : TF_NOOPT);
            return 0;
        case 0x10:
        case 0x101:
        case 0x102:
        case 0x20:
        case 0x201:
            if ((err = copyin_int(val, size, &v)))
                return err;
            if (v < 0)
                return E_INVAL;
            if (name == 0x10) {
                s->keepidle = v;
                mhs_setint(f->host, MHS_OPT_TCP_KEEPIDLE, v ? v : 1);
            } else if (name == 0x101) {
                s->keepintvl = v;
                mhs_setint(f->host, MHS_OPT_TCP_KEEPINTVL, v ? v : 1);
            } else if (name == 0x102) {
                s->keepcnt = v;
                mhs_setint(f->host, MHS_OPT_TCP_KEEPCNT, v ? v : 1);
            } else if (name == 0x20) {
                s->conntimeo = v;
            } else {
                s->notsent_lowat = v;
                mhs_setint(f->host, MHS_OPT_TCP_NOTSENT_LOWAT, v);
            }
            return 0;
        default:
            return E_NOPROTOOPT;
        }
    }
    int lv = ip_level(s, level);
    if (lv < 0)
        return E_INVAL;
    if ((name == 12 || name == 13)) {
        uint32_t need = lv == P_IP ? 8 : 20;
        uint8_t req[20];
        if ((uint32_t)size < need)
            return E_INVAL;
        if (!mac_copyin(req, val, need))
            return E_FAULT;
        int64_t rc = mhs_membership(f->host, lv == P_IPV6, name == 12, req, need);
        return rc < 0 ? (int)-rc : 0;
    }
    int opt = int_opt(lv, name);
    if (opt < 0)
        return E_NOPROTOOPT;
    if (lv == P_IP && (name == 10 || name == 11) && (uint32_t)size >= 1 && (uint32_t)size < 4) {
        uint8_t b;
        if (!mac_copyin(&b, val, 1))
            return E_FAULT;
        v = b;
    } else if ((err = copyin_int(val, size, &v))) {
        return err;
    }
    if (opt == MHS_OPT_IPV6_UNICAST_HOPS) {
        if (v < -1 || v > 255)
            return E_INVAL;
        s->hops6 = v;
    }
    int64_t rc = mhs_setint(f->host, opt, v);
    return rc < 0 ? (int)-rc : 0;
}

static int do_setsockopt(uint64_t fd, uint32_t level, uint32_t name, uint64_t val, uint64_t size)
{
    if (!val && (uint32_t)size)
        return E_FAULT;
    mac_fd *f;
    int err = sock_of(fd, &f);
    if (err)
        return err;
    if ((eff_state(f) & (ST_CANTRCV | ST_CANTSEND)) == (ST_CANTRCV | ST_CANTSEND))
        return E_INVAL;
    if (level == SOL)
        return set_socket_level(f, name, val, size);
    return set_proto_level(f, level, name, val, size);
}

static int get_socket_level(mac_fd *f, uint32_t name, uint8_t *out, uint32_t *len)
{
    mac_sock *s = f->sock;
    int32_t v = 0;
    *len = 4;
    switch (name) {
    case SO_LINGER_D:
    case SO_LINGER_SEC_D: {
        int32_t l[2] = { (s->options & SO_LINGER_D) ? 1 : 0, name == SO_LINGER_D ? s->linger : s->linger / HZ };
        memcpy(out, l, 8);
        *len = 8;
        return 0;
    }
    case SO_DEBUG_D:
    case SO_KEEPALIVE_D:
    case SO_DONTROUTE_D:
    case 0x40:
    case SO_BROADCAST_D:
    case SO_REUSEADDR_D:
    case SO_REUSEPORT_D:
    case SO_OOBINLINE_D:
    case 0x400:
    case 0x800:
    case 0x40000:
    case 0x2000:
    case 0x4000:
    case 0x8000:
    case 0x10000:
    case 0x20000:
        v = (int32_t)(s->options & name);
        break;
    case SO_TYPE_D:
        v = s->type;
        break;
    case SO_NREAD_D:
    case SO_NWRITE_D: {
        if (name == SO_NWRITE_D && s->domain == AF_UNIX_D)
            break;
        int64_t rc = mhs_getint(f->host, name == SO_NREAD_D ? MHS_OPT_NREAD : MHS_OPT_NWRITE, &v);
        if (rc < 0)
            v = 0;
        break;
    }
    case SO_NUMRCVPKT_D: {
        if (s->type != T_DGRAM)
            return E_NOPROTOOPT;
        uint32_t r = mac_sock_ready(f);
        v = (r & MHS_R) ? 1 : 0;
        break;
    }
    case SO_ERROR_D: {
        int64_t rc = mhs_getint(f->host, MHS_OPT_ERROR, &v);
        if (rc < 0)
            v = 0;
        break;
    }
    case SO_SNDBUF_D: v = s->snd_hiwat; break;
    case SO_RCVBUF_D: v = s->rcv_hiwat; break;
    case SO_SNDLOWAT_D: v = s->snd_lowat; break;
    case SO_RCVLOWAT_D: v = s->rcv_lowat; break;
    case SO_SNDTIMEO_D:
    case SO_RCVTIMEO_D: {
        int k = name == SO_RCVTIMEO_D;
        memcpy(out, s->timeo[k], 16);
        *len = 16;
        return 0;
    }
    case SO_NOSIGPIPE_D: v = (int32_t)(s->flags & SOF_NOSIGPIPE); break;
    case SO_NOADDRERR_D: v = (int32_t)(s->flags & SOF_NOADDRAVAIL); break;
    case SO_TRAFFIC_CLASS_D: v = s->tclass; break;
    case SO_NET_SERVICE_TYPE_D: v = s->svctype; break;
    case SO_RANDOMPORT_D: v = 0; break;
    case SO_DEFUNCTOK_D: v = 1; break;
    case SO_ISDEFUNCT_D: v = 0; break;
    case SO_LABEL_D:
    case SO_PEERLABEL_D: return E_OPNOTSUPP;
    default: return E_NOPROTOOPT;
    }
    memcpy(out, &v, 4);
    return 0;
}

static int get_unix_level(mac_fd *f, uint32_t name, uint8_t *out, uint32_t *len)
{
    mac_sock *s = f->sock;
    uint32_t pid = 0, uid = 0, gid = 0;
    bool conn = (s->state & ST_CONNECTED) && mhs_peercred(f->host, &pid, &uid, &gid) == 0;
    switch (name) {
    case 1: {
        if (!conn)
            return s->type == T_STREAM ? E_NOTCONN : E_INVAL;
        memset(out, 0, 76);
        wr32(out + 4, uid);
        int16_t one = 1;
        memcpy(out + 8, &one, 2);
        wr32(out + 12, gid);
        *len = 76;
        return 0;
    }
    case 2:
    case 3:
        if (!conn)
            return E_NOTCONN;
        wr32(out, pid);
        *len = 4;
        return 0;
    case 4:
    case 5:
        if (!conn)
            return E_NOTCONN;
        memset(out, 0, 16);
        *len = 16;
        return 0;
    default:
        return E_OPNOTSUPP;
    }
}

static int get_proto_level(mac_fd *f, uint32_t level, uint32_t name, uint8_t *out, uint32_t *len, uint32_t valsize)
{
    mac_sock *s = f->sock;
    int32_t v = 0;
    *len = 4;
    if (s->domain == AF_UNIX_D)
        return get_unix_level(f, name, out, len);
    if (s->type == T_STREAM && level == P_TCP) {
        switch (name) {
        case 1:
            mhs_getint(f->host, MHS_OPT_TCP_NODELAY, &v);
            v = v ? 4 : 0;
            break;
        case 2: {
            int64_t rc = mhs_getint(f->host, MHS_OPT_TCP_MAXSEG, &v);
            if (rc < 0)
                return (int)-rc;
            break;
        }
        case 4: v = (int32_t)(s->tcpflags & TF_NOPUSH); break;
        case 8: v = (int32_t)(s->tcpflags & TF_NOOPT); break;
        case 0x10: v = s->keepidle; break;
        case 0x101: v = s->keepintvl; break;
        case 0x102: v = s->keepcnt; break;
        case 0x20: v = s->conntimeo; break;
        case 0x201: v = s->notsent_lowat; break;
        default: return E_NOPROTOOPT;
        }
        memcpy(out, &v, 4);
        return 0;
    }
    int lv = ip_level(s, level);
    if (lv < 0)
        return E_INVAL;
    int opt = int_opt(lv, name);
    if (opt < 0)
        return E_NOPROTOOPT;
    if (opt == MHS_OPT_IPV6_UNICAST_HOPS) {
        v = s->hops6;
    } else {
        int64_t rc = mhs_getint(f->host, opt, &v);
        if (rc < 0)
            return (int)-rc;
    }
    if (opt == MHS_OPT_V6ONLY)
        v = v != 0;
    if (lv == P_IP && (name == 10 || name == 11) && valsize < 4) {
        out[0] = (uint8_t)v;
        *len = 1;
        return 0;
    }
    memcpy(out, &v, 4);
    return 0;
}

static int do_getsockopt(uint64_t fd, uint32_t level, uint32_t name, uint64_t val, uint64_t alen)
{
    mac_fd *f;
    int err = sock_of(fd, &f);
    if (err)
        return err;
    uint32_t valsize = 0;
    if (val && !mac_copyin(&valsize, alen, 4))
        return E_FAULT;
    uint8_t out[128];
    uint32_t len = 0;
    err = level == SOL ? get_socket_level(f, name, out, &len) : get_proto_level(f, level, name, out, &len, valsize);
    if (err)
        return err;
    uint32_t n = len < valsize ? len : valsize;
    if (n && val && !mac_copyout(val, out, n))
        return E_FAULT;
    return mac_copyout(alen, &n, 4) ? 0 : E_FAULT;
}

typedef struct xfer {
    uint32_t n;
    uint64_t total;
    uint64_t (*v)[2];
    mh_iov *h;
} xfer;

static void xfer_free(xfer *x)
{
    free(x->v);
    free(x->h);
    x->v = NULL;
    x->h = NULL;
}

static int xfer_load(xfer *x, uint64_t iov_at, uint32_t n)
{
    x->n = n;
    x->total = 0;
    x->v = malloc(sizeof *x->v * (n ? n : 1));
    x->h = malloc(sizeof *x->h * (n ? n : 1));
    if (!x->v || !x->h) {
        xfer_free(x);
        return E_NOMEM;
    }
    if (n && !mac_copyin(x->v, iov_at, 16ull * n)) {
        xfer_free(x);
        return E_FAULT;
    }
    for (uint32_t i = 0; i < n; i++) {
        if (x->v[i][1] > INT64_MAX || x->total + x->v[i][1] > INT64_MAX) {
            xfer_free(x);
            return E_INVAL;
        }
        x->total += x->v[i][1];
    }
    return 0;
}

static void xfer_one(xfer *x, uint64_t buf, uint64_t len, uint64_t store[2], mh_iov *h)
{
    store[0] = buf;
    store[1] = len;
    x->n = 1;
    x->total = len;
    x->v = (uint64_t(*)[2])store;
    x->h = h;
}

static int xfer_map(xfer *x, bool to_guest)
{
    for (uint32_t i = 0; i < x->n; i++) {
        if (x->v[i][1] && !mac_user_span(x->v[i][0], x->v[i][1], to_guest ? RL_VM_W : RL_VM_R))
            return E_FAULT;
        x->h[i].base = x->v[i][1] ? mac_host(x->v[i][0]) : NULL;
        x->h[i].len = x->v[i][1];
    }
    return 0;
}

typedef struct sendreq {
    uint64_t name;
    uint32_t namelen;
    uint64_t control;
    uint32_t controllen;
    int flags;
} sendreq;

static int internalize(const uint8_t *ctl, uint32_t len, int *fds, int *nfds)
{
    uint32_t cl = rd32(ctl);
    int32_t level = (int32_t)rd32(ctl + 4), type = (int32_t)rd32(ctl + 8);
    if (type != 1 || level != SOL || cl != len)
        return E_INVAL;
    uint32_t n = (cl - 12) / 4;
    if (n > MAX_PASS)
        return E_MSGSIZE;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t g = rd32(ctl + 12 + 4 * i);
        if (g >= MAC_FDS || !mac.fds[g].used)
            return E_BADF;
        const mac_fd *t = &mac.fds[g];
        if (t->mem || t->host < 0 || t->dtype == MAC_DTYPE_KQUEUE)
            return E_INVAL;
        fds[i] = t->host;
    }
    *nfds = (int)n;
    return 0;
}

static int sock_send(mac_fd *f, xfer *x, const sendreq *q, uint64_t r[2])
{
    mac_sock *s = f->sock;
    int err;
    mhs_addr to, *top = NULL;
    uint8_t ctl[2048];
    if (q->name) {
        gaddr g;
        if ((err = get_addr(s, q->name, q->namelen, true, &g)))
            return err;
        if (s->domain == AF_UNIX_D) {
            if (s->type != T_STREAM && !(s->state & ST_CONNECTED)) {
                if ((err = unix_path(&g, &to)))
                    return err;
                top = &to;
            } else if (s->type != T_STREAM) {
                top = &to;
            }
        } else {
            if ((err = inet_addr_of(s, &g, OP_SEND, &to)))
                return err;
            top = &to;
        }
    }
    if (q->control) {
        if (q->controllen < 12)
            return E_INVAL;
        if (q->controllen > 0x3fffffffu || (q->controllen - 12) * 2 + 12 > 2048)
            return E_INVAL;
        if (!mac_copyin(ctl, q->control, q->controllen))
            return E_FAULT;
    }
    if (s->type != T_STREAM && (q->flags & M_OOB))
        return E_OPNOTSUPP;
    if (x->total > 0x7fffffff || (s->type == T_STREAM && (q->flags & M_EOR)))
        return E_INVAL;
    refresh(f);
    if (s->state & ST_CANTSEND) {
        post_sigpipe(s, q->flags);
        return E_PIPE;
    }
    if (!(s->state & ST_CONNECTED)) {
        if (connreq(s)) {
            if (x->total != 0 || !q->control)
                return E_NOTCONN;
        } else if (!top) {
            return E_DESTADDRREQ;
        }
    }
    if (s->domain == AF_UNIX_D && (q->flags & M_OOB))
        return E_OPNOTSUPP;
    if (!connreq(s) && x->total > (uint64_t)s->snd_hiwat)
        return E_MSGSIZE;
    if (!connreq(s) && top && (s->state & ST_CONNECTED))
        return E_ISCONN;
    int fds[MAX_PASS], nfds = 0;
    if (q->control) {
        if (s->domain != AF_UNIX_D)
            return E_INVAL;
        if ((err = internalize(ctl, q->controllen, fds, &nfds)))
            return err;
    }
    if ((err = xfer_map(x, false)))
        return err;
    int64_t k = mhs_send(f->host, x->h, (int)x->n, top, fds, nfds, q->flags);
    if (k == -E_PIPE)
        post_sigpipe(s, q->flags);
    if (k < 0)
        return (int)-k;
    r[0] = (uint64_t)k;
    return 0;
}

static int install_fd(int h)
{
    int domain = 0, type = 0;
    bool listening = false, connected = false, fifo = false;
    int64_t is = mhs_describe(h, &domain, &type, &listening, &connected, &fifo);
    int g = mac_fd_alloc(0);
    if (g < 0)
        return -1;
    mac_fd *f = &mac.fds[g];
    f->host = h;
    if (is == 1) {
        mac_sock *s = sock_new(domain, type, 0);
        if (!s) {
            f->used = false;
            return -1;
        }
        s->state = (listening ? ST_LISTEN : 0) | (connected ? ST_CONNECTED : 0) | ST_BOUND;
        f->dtype = MAC_DTYPE_SOCKET;
        f->sock = s;
    } else {
        f->dtype = fifo ? MAC_DTYPE_PIPE : MAC_DTYPE_VNODE;
        mh_fd_path(h, f->path, sizeof f->path);
    }
    return g;
}

typedef struct recvout {
    uint32_t namelen;
    uint32_t controllen;
    int32_t flags;
} recvout;

static int sock_recv(mac_fd *f, xfer *x, uint64_t name, uint32_t namelen, uint64_t control, uint32_t controllen, int flags,
                     recvout *o, uint64_t r[2])
{
    mac_sock *s = f->sock;
    if (x->total > 0x7fffffff)
        return E_INVAL;
    if ((flags & M_OOB) && !(s->type == T_STREAM && s->domain != AF_UNIX_D))
        return E_OPNOTSUPP;
    refresh(f);
    if (connreq(s) && !(s->state & (ST_CONNECTED | ST_CONNECTING)))
        return E_NOTCONN;
    int err = xfer_map(x, true);
    if (err)
        return err;
    mhs_addr from;
    int fds[MAX_PASS], nfds = control ? MAX_PASS : 0, of = 0;
    int64_t k = mhs_recv(f->host, x->h, (int)x->n, &from, fds, &nfds, flags & ~(int)M_NOSIGNAL, &of);
    if (k < 0)
        return (int)-k;
    r[0] = (uint64_t)k;
    o->flags = (flags & ~M_EOR) | of;
    o->namelen = namelen;
    o->controllen = controllen;
    if (name) {
        uint8_t sa[256];
        uint32_t sl = 0;
        if (s->type != T_STREAM) {
            sl = put_addr(NULL, &from, sa);
            if (s->domain == AF_UNIX_D && (from.family != AF_UNIX_D || !from.path[0]))
                sl = noname(sa);
        }
        uint32_t n = (int32_t)namelen <= 0 || !sl ? 0 : namelen < sl ? namelen : sl;
        if (!n || mac_copyout(name, sa, n))
            o->namelen = sl;
    }
    if (control) {
        uint8_t ctl[12 + 4 * MAX_PASS];
        uint32_t cl = 0;
        if (nfds) {
            int got = 0;
            for (int i = 0; i < nfds; i++) {
                int g = install_fd(fds[i]);
                if (g < 0) {
                    for (int j = i; j < nfds; j++)
                        mhs_close(fds[j]);
                    break;
                }
                wr32(ctl + 12 + 4 * got++, (uint32_t)g);
            }
            cl = 12 + 4 * (uint32_t)got;
            wr32(ctl, cl);
            wr32(ctl + 4, SOL);
            wr32(ctl + 8, 1);
        }
        uint32_t space = (cl + 3) & ~3u;
        uint32_t tocopy = controllen >= space ? space : controllen;
        if (tocopy < space)
            o->flags |= M_CTRUNC;
        if (space > cl)
            memset(ctl + cl, 0, space - cl);
        if (tocopy && !mac_copyout(control, ctl, tocopy))
            return E_FAULT;
        o->controllen = tocopy;
    }
    return 0;
}

static int do_sendto(const uint64_t a[8], uint64_t r[2])
{
    if (a[2] > INT64_MAX)
        return E_INVAL;
    mac_fd *f;
    int err = sock_of(a[0], &f);
    if (err)
        return err;
    uint64_t store[2];
    mh_iov h;
    xfer x;
    xfer_one(&x, a[1], a[2], store, &h);
    sendreq q = { a[4], (uint32_t)a[5], 0, 0, (int)(uint32_t)a[3] };
    return sock_send(f, &x, &q, r);
}

static int do_recvfrom(const uint64_t a[8], uint64_t r[2])
{
    uint32_t namelen = 0;
    if (a[5] && !mac_copyin(&namelen, a[5], 4))
        return E_FAULT;
    mac_fd *f;
    int err = sock_of(a[0], &f);
    if (err)
        return err;
    uint64_t store[2];
    mh_iov h;
    xfer x;
    xfer_one(&x, a[1], a[2], store, &h);
    recvout o;
    if ((err = sock_recv(f, &x, a[4], namelen, 0, 0, (int)(uint32_t)a[3], &o, r)))
        return err;
    if (a[4] && a[5] && !mac_copyout(a[5], &o.namelen, 4))
        return E_FAULT;
    return 0;
}

static int do_msg(bool send, const uint64_t a[8], uint64_t r[2])
{
    uint8_t m[48];
    if (!mac_copyin(m, a[1], 48))
        return E_FAULT;
    int32_t iovlen = (int32_t)rd32(m + 24);
    if (iovlen <= 0 || iovlen > UIO_MAXIOV)
        return E_MSGSIZE;
    xfer x;
    int err = xfer_load(&x, rd64(m + 16), (uint32_t)iovlen);
    if (err)
        return err;
    mac_fd *f;
    if ((err = sock_of(a[0], &f))) {
        xfer_free(&x);
        return err;
    }
    int flags = (int)(uint32_t)a[2];
    if (send) {
        sendreq q = { rd64(m), rd32(m + 8), rd64(m + 32), rd32(m + 40), flags };
        err = sock_send(f, &x, &q, r);
    } else {
        recvout o;
        err = sock_recv(f, &x, rd64(m), rd32(m + 8), rd64(m + 32), rd32(m + 40), flags, &o, r);
        if (!err) {
            wr32(m + 8, o.namelen);
            wr32(m + 40, o.controllen);
            wr32(m + 44, (uint32_t)o.flags);
            if (!mac_copyout(a[1], m, 48))
                err = E_FAULT;
        }
    }
    xfer_free(&x);
    return err;
}

int mac_sock_rw(mac_fd *f, bool write, const mh_iov *v, int n, uint64_t r[2])
{
    mac_sock *s = f->sock;
    uint64_t total = 0;
    for (int i = 0; i < n; i++)
        total += v[i].len;
    refresh(f);
    int64_t k;
    if (write) {
        if (s->state & ST_CANTSEND) {
            post_sigpipe(s, 0);
            return E_PIPE;
        }
        if (!(s->state & ST_CONNECTED))
            return connreq(s) ? E_NOTCONN : E_DESTADDRREQ;
        if (!connreq(s) && total > (uint64_t)s->snd_hiwat)
            return E_MSGSIZE;
        k = mhs_send(f->host, v, n, NULL, NULL, 0, 0);
        if (k == -E_PIPE)
            post_sigpipe(s, 0);
    } else {
        if (connreq(s) && !(s->state & (ST_CONNECTED | ST_CONNECTING)))
            return E_NOTCONN;
        int nfds = 0, of = 0;
        k = mhs_recv(f->host, (mh_iov *)v, n, NULL, NULL, &nfds, 0, &of);
    }
    if (k < 0)
        return (int)-k;
    r[0] = (uint64_t)k;
    return 0;
}

int mac_sys_a_sock(rl_ctx *c, uint32_t nr, const uint64_t a[8], uint64_t r[2])
{
    (void)c;
    r[0] = 0;
    switch (nr) {
    case 97:
        return do_socket((int)(uint32_t)a[0], (int)(uint32_t)a[1], (int)(uint32_t)a[2], r);
    case 135:
        return do_socketpair((int)(uint32_t)a[0], (int)(uint32_t)a[1], (int)(uint32_t)a[2], a[3]);
    case 104:
        return do_bind(a[0], a[1], a[2]);
    case 98:
        return do_connect(a[0], a[1], a[2]);
    case 106:
        return do_listen(a[0], (int)(uint32_t)a[1]);
    case 30:
        return do_accept(a[0], a[1], a[2], r);
    case 31:
        return do_name(true, a[0], a[1], a[2]);
    case 32:
        return do_name(false, a[0], a[1], a[2]);
    case 105:
        return do_setsockopt(a[0], (uint32_t)a[1], (uint32_t)a[2], a[3], a[4]);
    case 118:
        return do_getsockopt(a[0], (uint32_t)a[1], (uint32_t)a[2], a[3], a[4]);
    case 134:
        return do_shutdown(a[0], (int)(uint32_t)a[1]);
    case 133:
        return do_sendto(a, r);
    case 29:
        return do_recvfrom(a, r);
    case 28:
        return do_msg(true, a, r);
    case 27:
        return do_msg(false, a, r);
    default:
        return E_INVAL;
    }
}
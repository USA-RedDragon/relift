/**
 * @file mhost_a_sock_posix.c
 * @brief mhost_a_sock.h over POSIX sockets: Linux, Android, macOS and iOS. Host handles stay above 2 and close on
 * exec; no call raises SIGPIPE (MSG_NOSIGNAL where the host has it, SO_NOSIGPIPE on Apple hosts). Readiness comes from
 * poll(2): on Linux POLLRDHUP tells a peer's end of data from a full hang-up; on Apple hosts, whose poll already
 * reports a read or a write end of file as POLLHUP, the read and write sides are asked one at a time.
 */
#if !defined(_WIN32)

#include "mac_priv.h"
#include "mhost_a_sock.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#if defined(__linux__)
#include <linux/sockios.h>
#endif

#if defined(MSG_NOSIGNAL) && !defined(__APPLE__)
#define HS_NOSIGNAL MSG_NOSIGNAL
#else
#define HS_NOSIGNAL 0
#endif
#if defined(MSG_CMSG_CLOEXEC)
#define HS_CMSG_CLOEXEC MSG_CMSG_CLOEXEC
#else
#define HS_CMSG_CLOEXEC 0
#endif

enum { MAX_PASS = 253 };

static int64_t fail(void) { return -(int64_t)mac_errno(errno); }

static int high(int fd)
{
    if (fd < 0)
        return fd;
    if (fd < 3) {
        int h = fcntl(fd, F_DUPFD_CLOEXEC, 3);
        int e = errno;
        close(fd);
        errno = e;
        return h;
    }
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    return fd;
}

static void quiet(int fd)
{
#if defined(SO_NOSIGPIPE)
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#else
    (void)fd;
#endif
}

static int host_domain(int d) { return d == 1 ? AF_UNIX : d == 2 ? AF_INET : d == 30 ? AF_INET6 : -1; }

static int host_type(int t) { return t == 1 ? SOCK_STREAM : t == 2 ? SOCK_DGRAM : t == 3 ? SOCK_RAW : t == 5 ? SOCK_SEQPACKET : -1; }

static int64_t to_host(const mhs_addr *a, struct sockaddr_storage *ss, socklen_t *len)
{
    memset(ss, 0, sizeof *ss);
    if (a->family == 1) {
        struct sockaddr_un *u = (struct sockaddr_un *)ss;
        size_t n = strlen(a->path);
        if (n >= sizeof u->sun_path)
            return -63;
        u->sun_family = AF_UNIX;
        memcpy(u->sun_path, a->path, n + 1);
        *len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + n + 1);
    } else if (a->family == 30) {
        struct sockaddr_in6 *s = (struct sockaddr_in6 *)ss;
        s->sin6_family = AF_INET6;
        memcpy(&s->sin6_port, a->port, 2);
        s->sin6_flowinfo = a->flow;
        memcpy(&s->sin6_addr, a->addr, 16);
        s->sin6_scope_id = a->scope;
        *len = sizeof *s;
    } else {
        struct sockaddr_in *s = (struct sockaddr_in *)ss;
        s->sin_family = a->family == 2 ? AF_INET : AF_UNSPEC;
        memcpy(&s->sin_port, a->port, 2);
        memcpy(&s->sin_addr, a->addr, 4);
        *len = sizeof *s;
    }
#if defined(__APPLE__)
    ss->ss_len = (uint8_t)*len;
#endif
    return 0;
}

static void from_host(const struct sockaddr_storage *ss, socklen_t len, mhs_addr *a)
{
    memset(a, 0, sizeof *a);
    if (len < (socklen_t)sizeof(sa_family_t))
        return;
    if (ss->ss_family == AF_INET) {
        const struct sockaddr_in *s = (const struct sockaddr_in *)ss;
        a->family = 2;
        memcpy(a->port, &s->sin_port, 2);
        memcpy(a->addr, &s->sin_addr, 4);
    } else if (ss->ss_family == AF_INET6) {
        const struct sockaddr_in6 *s = (const struct sockaddr_in6 *)ss;
        a->family = 30;
        memcpy(a->port, &s->sin6_port, 2);
        a->flow = s->sin6_flowinfo;
        memcpy(a->addr, &s->sin6_addr, 16);
        a->scope = s->sin6_scope_id;
    } else if (ss->ss_family == AF_UNIX) {
        const struct sockaddr_un *u = (const struct sockaddr_un *)ss;
        a->family = 1;
        size_t off = offsetof(struct sockaddr_un, sun_path);
        size_t n = len > off ? (size_t)len - off : 0;
        if (n > sizeof u->sun_path)
            n = sizeof u->sun_path;
        if (n && u->sun_path[0]) {
            size_t k = strnlen(u->sun_path, n);
            if (k >= sizeof a->path)
                k = sizeof a->path - 1;
            memcpy(a->path, u->sun_path, k);
        }
    }
}

int64_t mhs_socket(int domain, int type, int proto)
{
    int d = host_domain(domain), t = host_type(type);
    if (d < 0)
        return -47;
    if (t < 0)
        return -43;
    int fd = high(socket(d, t, proto));
    if (fd < 0)
        return fail();
    quiet(fd);
    return fd;
}

int64_t mhs_socketpair(int type, int h[2])
{
    int t = host_type(type);
    if (t < 0)
        return -43;
    int sv[2];
    if (socketpair(AF_UNIX, t, 0, sv) != 0)
        return fail();
    for (int i = 0; i < 2; i++) {
        h[i] = high(sv[i]);
        quiet(h[i]);
    }
    if (h[0] < 0 || h[1] < 0) {
        if (h[0] >= 0)
            close(h[0]);
        if (h[1] >= 0)
            close(h[1]);
        return -24;
    }
    return 0;
}

int64_t mhs_bind(int h, const mhs_addr *a)
{
    struct sockaddr_storage ss;
    socklen_t len;
    int64_t e = to_host(a, &ss, &len);
    if (e)
        return e;
    return bind(h, (struct sockaddr *)&ss, len) == 0 ? 0 : fail();
}

int64_t mhs_connect(int h, const mhs_addr *a)
{
    struct sockaddr_storage ss;
    socklen_t len;
    int64_t e = to_host(a, &ss, &len);
    if (e)
        return e;
    return connect(h, (struct sockaddr *)&ss, len) == 0 ? 0 : fail();
}

int64_t mhs_listen(int h, int backlog) { return listen(h, backlog) == 0 ? 0 : fail(); }

int64_t mhs_accept(int h, mhs_addr *peer)
{
    struct sockaddr_storage ss;
    socklen_t len = sizeof ss;
    memset(&ss, 0, sizeof ss);
    int fd = high(accept(h, (struct sockaddr *)&ss, &len));
    if (fd < 0)
        return fail();
    quiet(fd);
    int fl = fcntl(h, F_GETFL);
    if (fl >= 0 && (fl & O_NONBLOCK))
        fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    from_host(&ss, len, peer);
    return fd;
}

int64_t mhs_name(int h, bool peer, mhs_addr *out)
{
    struct sockaddr_storage ss;
    socklen_t len = sizeof ss;
    memset(&ss, 0, sizeof ss);
    int rc = peer ? getpeername(h, (struct sockaddr *)&ss, &len) : getsockname(h, (struct sockaddr *)&ss, &len);
    if (rc != 0)
        return fail();
    from_host(&ss, len, out);
    return 0;
}

int64_t mhs_shutdown(int h, int how)
{
    int w = how == 0 ? SHUT_RD : how == 1 ? SHUT_WR : SHUT_RDWR;
    return shutdown(h, w) == 0 ? 0 : fail();
}

static int send_flags(int f)
{
    return (f & 1 ? MSG_OOB : 0) | (f & 4 ? MSG_DONTROUTE : 0) | (f & 8 ? MSG_EOR : 0) | (f & 0x80 ? MSG_DONTWAIT : 0) | HS_NOSIGNAL;
}

int64_t mhs_send(int h, const mh_iov *v, int n, const mhs_addr *to, const int *fds, int nfds, int flags)
{
    struct sockaddr_storage ss;
    socklen_t len = 0;
    struct msghdr m;
    memset(&m, 0, sizeof m);
    if (to) {
        int64_t e = to_host(to, &ss, &len);
        if (e)
            return e;
        m.msg_name = &ss;
        m.msg_namelen = len;
    }
    m.msg_iov = (struct iovec *)(void *)v;
    m.msg_iovlen = n;
    union {
        struct cmsghdr h;
        char b[CMSG_SPACE(sizeof(int) * MAX_PASS)];
    } c;
    if (nfds > 0) {
        if (nfds > MAX_PASS)
            return -40;
        memset(&c, 0, sizeof c);
        m.msg_control = c.b;
        m.msg_controllen = CMSG_SPACE(sizeof(int) * (size_t)nfds);
        struct cmsghdr *cm = CMSG_FIRSTHDR(&m);
        cm->cmsg_level = SOL_SOCKET;
        cm->cmsg_type = SCM_RIGHTS;
        cm->cmsg_len = CMSG_LEN(sizeof(int) * (size_t)nfds);
        memcpy(CMSG_DATA(cm), fds, sizeof(int) * (size_t)nfds);
    }
    ssize_t k = sendmsg(h, &m, send_flags(flags));
    return k < 0 ? fail() : k;
}

int64_t mhs_recv(int h, mh_iov *v, int n, mhs_addr *from, int *fds, int *nfds, int flags, int *out_flags)
{
    struct sockaddr_storage ss;
    memset(&ss, 0, sizeof ss);
    struct msghdr m;
    memset(&m, 0, sizeof m);
    m.msg_name = &ss;
    m.msg_namelen = sizeof ss;
    m.msg_iov = (struct iovec *)(void *)v;
    m.msg_iovlen = n;
    union {
        struct cmsghdr h;
        char b[CMSG_SPACE(sizeof(int) * MAX_PASS)];
    } c;
    m.msg_control = c.b;
    m.msg_controllen = sizeof c.b;
    int hf = (flags & 1 ? MSG_OOB : 0) | (flags & 2 ? MSG_PEEK : 0) | (flags & 0x40 ? MSG_WAITALL : 0) | (flags & 0x80 ? MSG_DONTWAIT : 0) |
             HS_CMSG_CLOEXEC;
    ssize_t k = recvmsg(h, &m, hf);
    if (k < 0)
        return fail();
    int max = *nfds, got = 0;
    for (struct cmsghdr *cm = CMSG_FIRSTHDR(&m); cm; cm = CMSG_NXTHDR(&m, cm)) {
        if (cm->cmsg_level != SOL_SOCKET || cm->cmsg_type != SCM_RIGHTS)
            continue;
        size_t cnt = (cm->cmsg_len - CMSG_LEN(0)) / sizeof(int);
        for (size_t i = 0; i < cnt; i++) {
            int fd;
            memcpy(&fd, CMSG_DATA(cm) + i * sizeof(int), sizeof fd);
            fd = high(fd);
            if (got < max && fd >= 0)
                fds[got++] = fd;
            else if (fd >= 0)
                close(fd);
        }
    }
    *nfds = got;
    if (from)
        from_host(&ss, m.msg_namelen, from);
    int of = m.msg_flags;
    *out_flags = (of & MSG_OOB ? 1 : 0) | (of & MSG_EOR ? 8 : 0) | (of & MSG_TRUNC ? 0x10 : 0) | (of & MSG_CTRUNC ? 0x20 : 0);
    return k;
}

static bool opt_of(int opt, int *level, int *name)
{
    switch (opt) {
    case MHS_OPT_REUSEADDR: *level = SOL_SOCKET; *name = SO_REUSEADDR; return true;
    case MHS_OPT_KEEPALIVE: *level = SOL_SOCKET; *name = SO_KEEPALIVE; return true;
    case MHS_OPT_DONTROUTE: *level = SOL_SOCKET; *name = SO_DONTROUTE; return true;
    case MHS_OPT_BROADCAST: *level = SOL_SOCKET; *name = SO_BROADCAST; return true;
    case MHS_OPT_OOBINLINE: *level = SOL_SOCKET; *name = SO_OOBINLINE; return true;
#if defined(SO_REUSEPORT)
    case MHS_OPT_REUSEPORT: *level = SOL_SOCKET; *name = SO_REUSEPORT; return true;
#endif
    case MHS_OPT_SNDBUF: *level = SOL_SOCKET; *name = SO_SNDBUF; return true;
    case MHS_OPT_RCVBUF: *level = SOL_SOCKET; *name = SO_RCVBUF; return true;
    case MHS_OPT_RCVLOWAT: *level = SOL_SOCKET; *name = SO_RCVLOWAT; return true;
    case MHS_OPT_ERROR: *level = SOL_SOCKET; *name = SO_ERROR; return true;
#if defined(SO_NREAD)
    case MHS_OPT_NREAD: *level = SOL_SOCKET; *name = SO_NREAD; return true;
#endif
#if defined(SO_NWRITE)
    case MHS_OPT_NWRITE: *level = SOL_SOCKET; *name = SO_NWRITE; return true;
#endif
    case MHS_OPT_TCP_NODELAY: *level = IPPROTO_TCP; *name = TCP_NODELAY; return true;
    case MHS_OPT_TCP_MAXSEG: *level = IPPROTO_TCP; *name = TCP_MAXSEG; return true;
#if defined(TCP_KEEPIDLE)
    case MHS_OPT_TCP_KEEPIDLE: *level = IPPROTO_TCP; *name = TCP_KEEPIDLE; return true;
#elif defined(TCP_KEEPALIVE)
    case MHS_OPT_TCP_KEEPIDLE: *level = IPPROTO_TCP; *name = TCP_KEEPALIVE; return true;
#endif
#if defined(TCP_KEEPINTVL)
    case MHS_OPT_TCP_KEEPINTVL: *level = IPPROTO_TCP; *name = TCP_KEEPINTVL; return true;
#endif
#if defined(TCP_KEEPCNT)
    case MHS_OPT_TCP_KEEPCNT: *level = IPPROTO_TCP; *name = TCP_KEEPCNT; return true;
#endif
#if defined(TCP_NOTSENT_LOWAT)
    case MHS_OPT_TCP_NOTSENT_LOWAT: *level = IPPROTO_TCP; *name = TCP_NOTSENT_LOWAT; return true;
#endif
    case MHS_OPT_IP_TOS: *level = IPPROTO_IP; *name = IP_TOS; return true;
    case MHS_OPT_IP_TTL: *level = IPPROTO_IP; *name = IP_TTL; return true;
    case MHS_OPT_IP_MULTICAST_TTL: *level = IPPROTO_IP; *name = IP_MULTICAST_TTL; return true;
    case MHS_OPT_IP_MULTICAST_LOOP: *level = IPPROTO_IP; *name = IP_MULTICAST_LOOP; return true;
    case MHS_OPT_V6ONLY: *level = IPPROTO_IPV6; *name = IPV6_V6ONLY; return true;
    case MHS_OPT_IPV6_UNICAST_HOPS: *level = IPPROTO_IPV6; *name = IPV6_UNICAST_HOPS; return true;
    case MHS_OPT_IPV6_MULTICAST_HOPS: *level = IPPROTO_IPV6; *name = IPV6_MULTICAST_HOPS; return true;
    case MHS_OPT_IPV6_MULTICAST_LOOP: *level = IPPROTO_IPV6; *name = IPV6_MULTICAST_LOOP; return true;
#if defined(IPV6_TCLASS)
    case MHS_OPT_IPV6_TCLASS: *level = IPPROTO_IPV6; *name = IPV6_TCLASS; return true;
#endif
    default: return false;
    }
}

static bool byte_opt(int opt)
{
#if defined(__APPLE__)
    return opt == MHS_OPT_IP_MULTICAST_TTL || opt == MHS_OPT_IP_MULTICAST_LOOP;
#else
    (void)opt;
    return false;
#endif
}

int64_t mhs_setint(int h, int opt, int value)
{
    int level, name;
    if (!opt_of(opt, &level, &name))
        return -42;
    if (byte_opt(opt)) {
        unsigned char b = (unsigned char)value;
        return setsockopt(h, level, name, &b, 1) == 0 ? 0 : fail();
    }
    return setsockopt(h, level, name, &value, sizeof value) == 0 ? 0 : fail();
}

int64_t mhs_getint(int h, int opt, int *value)
{
    int level, name;
#if !defined(SO_NREAD)
    if (opt == MHS_OPT_NREAD)
        return ioctl(h, FIONREAD, value) == 0 ? 0 : fail();
#endif
#if !defined(SO_NWRITE)
    if (opt == MHS_OPT_NWRITE) {
#if defined(SIOCOUTQ)
        return ioctl(h, SIOCOUTQ, value) == 0 ? 0 : fail();
#else
        *value = 0;
        return 0;
#endif
    }
#endif
    if (!opt_of(opt, &level, &name))
        return -42;
    if (byte_opt(opt)) {
        unsigned char b = 0;
        socklen_t n = 1;
        if (getsockopt(h, level, name, &b, &n) != 0)
            return fail();
        *value = b;
        return 0;
    }
    socklen_t n = sizeof *value;
    *value = 0;
    if (getsockopt(h, level, name, value, &n) != 0)
        return fail();
    if (opt == MHS_OPT_ERROR && *value)
        *value = mac_errno(*value);
    return 0;
}

int64_t mhs_settimeo(int h, bool send, int64_t us)
{
    struct timeval tv = { (time_t)(us / 1000000), (suseconds_t)(us % 1000000) };
    return setsockopt(h, SOL_SOCKET, send ? SO_SNDTIMEO : SO_RCVTIMEO, &tv, sizeof tv) == 0 ? 0 : fail();
}

int64_t mhs_setlinger(int h, bool on, int seconds)
{
    struct linger l = { on ? 1 : 0, seconds };
    return setsockopt(h, SOL_SOCKET, SO_LINGER, &l, sizeof l) == 0 ? 0 : fail();
}

int64_t mhs_membership(int h, bool v6, bool join, const uint8_t *req, uint32_t len)
{
    if (!v6) {
        struct ip_mreq m;
        if (len < sizeof m)
            return -22;
        memcpy(&m, req, sizeof m);
        return setsockopt(h, IPPROTO_IP, join ? IP_ADD_MEMBERSHIP : IP_DROP_MEMBERSHIP, &m, sizeof m) == 0 ? 0 : fail();
    }
    struct ipv6_mreq m;
    if (len < sizeof m)
        return -22;
    memcpy(&m, req, sizeof m);
#if defined(IPV6_JOIN_GROUP)
    int name = join ? IPV6_JOIN_GROUP : IPV6_LEAVE_GROUP;
#else
    int name = join ? IPV6_ADD_MEMBERSHIP : IPV6_DROP_MEMBERSHIP;
#endif
    return setsockopt(h, IPPROTO_IPV6, name, &m, sizeof m) == 0 ? 0 : fail();
}

int64_t mhs_peercred(int h, uint32_t *pid, uint32_t *uid, uint32_t *gid)
{
#if defined(SO_PEERCRED) && defined(__linux__)
    struct ucred c;
    socklen_t n = sizeof c;
    if (getsockopt(h, SOL_SOCKET, SO_PEERCRED, &c, &n) != 0)
        return fail();
    *pid = (uint32_t)c.pid;
    *uid = (uint32_t)c.uid;
    *gid = (uint32_t)c.gid;
    return 0;
#elif defined(__APPLE__)
    uid_t u;
    gid_t g;
    if (getpeereid(h, &u, &g) != 0)
        return fail();
    pid_t p = 0;
    socklen_t n = sizeof p;
    if (getsockopt(h, 0, 2, &p, &n) != 0)
        return fail();
    *pid = (uint32_t)p;
    *uid = (uint32_t)u;
    *gid = (uint32_t)g;
    return 0;
#else
    (void)h;
    *pid = *uid = *gid = 0;
    return -45;
#endif
}

int64_t mhs_close(int h) { return close(h) == 0 ? 0 : fail(); }

int64_t mhs_dup(int h)
{
    int fd = fcntl(h, F_DUPFD_CLOEXEC, 3);
    return fd < 0 ? fail() : fd;
}

int64_t mhs_read(int h, void *buf, size_t n)
{
    ssize_t k = read(h, buf, n);
    return k < 0 ? fail() : k;
}

int64_t mhs_write(int h, const void *buf, size_t n)
{
    ssize_t k = send(h, buf, n, HS_NOSIGNAL);
    if (k < 0 && errno == ENOTSOCK)
        k = write(h, buf, n);
    return k < 0 ? fail() : k;
}

int64_t mhs_disconnect(int h)
{
    struct sockaddr_storage ss;
    memset(&ss, 0, sizeof ss);
    ss.ss_family = AF_UNSPEC;
#if defined(__APPLE__)
    ss.ss_len = sizeof(struct sockaddr_in);
#endif
    if (connect(h, (struct sockaddr *)&ss, sizeof(struct sockaddr_in)) != 0 && errno != EAFNOSUPPORT)
        return fail();
    return 0;
}

int64_t mhs_describe(int h, int *domain, int *type, bool *listening, bool *connected, bool *fifo)
{
    struct stat st;
    if (fstat(h, &st) != 0)
        return fail();
    *fifo = S_ISFIFO(st.st_mode);
    if (!S_ISSOCK(st.st_mode))
        return 0;
    int t = 0, acc = 0;
    socklen_t n = sizeof t;
    getsockopt(h, SOL_SOCKET, SO_TYPE, &t, &n);
    *type = t == SOCK_STREAM ? 1 : t == SOCK_DGRAM ? 2 : t == SOCK_RAW ? 3 : t == SOCK_SEQPACKET ? 5 : t;
    struct sockaddr_storage ss;
    socklen_t len = sizeof ss;
    memset(&ss, 0, sizeof ss);
    getsockname(h, (struct sockaddr *)&ss, &len);
    *domain = ss.ss_family == AF_UNIX ? 1 : ss.ss_family == AF_INET ? 2 : ss.ss_family == AF_INET6 ? 30 : 0;
    n = sizeof acc;
#if defined(SO_ACCEPTCONN)
    getsockopt(h, SOL_SOCKET, SO_ACCEPTCONN, &acc, &n);
#endif
    *listening = acc != 0;
    len = sizeof ss;
    *connected = getpeername(h, (struct sockaddr *)&ss, &len) == 0;
    return 1;
}

int64_t mhs_now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static short poll_one(int h, short ev)
{
    struct pollfd p = { h, ev, 0 };
    int rc;
    do
        rc = poll(&p, 1, 0);
    while (rc < 0 && errno == EINTR);
    return rc > 0 ? p.revents : 0;
}

int64_t mhs_ready(int h, int kind, uint32_t *flags)
{
    uint32_t f = 0;
    if (kind == MHS_KIND_SOCKET) {
#if defined(__APPLE__)
        short r = poll_one(h, POLLIN), w = poll_one(h, POLLOUT);
        if (h < FD_SETSIZE) {
            fd_set ex;
            FD_ZERO(&ex);
            FD_SET(h, &ex);
            struct timeval tv = { 0, 0 };
            if (select(h + 1, NULL, NULL, &ex, &tv) > 0)
                f |= MHS_PRI;
        }
        f |= (r & POLLIN ? MHS_R : 0) | (r & POLLHUP ? MHS_REOF : 0) | (w & POLLOUT ? MHS_W : 0) |
             (w & POLLHUP ? MHS_WEOF : 0) | ((r | w) & POLLERR ? MHS_ERR : 0);
#else
        short ev = POLLIN | POLLPRI | POLLOUT;
#if defined(POLLRDHUP)
        ev |= POLLRDHUP;
#endif
        short r = poll_one(h, ev);
        f |= (r & POLLIN ? MHS_R : 0) | (r & POLLPRI ? MHS_PRI : 0) | (r & POLLOUT ? MHS_W : 0) | (r & POLLERR ? MHS_ERR : 0);
        if ((r & POLLPRI) && (r & POLLIN) && !(r & (POLLHUP | POLLERR))) {
            char c;
            ssize_t k = recv(h, &c, 1, MSG_PEEK | MSG_DONTWAIT);
            if (k < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
                f &= ~(uint32_t)MHS_R;
        }
        if (r & POLLHUP)
            f |= MHS_REOF | MHS_WEOF;
#if defined(POLLRDHUP)
        if (r & POLLRDHUP)
            f |= MHS_REOF;
#endif
#endif
    } else if (kind == MHS_KIND_PIPE) {
        int fl = fcntl(h, F_GETFL);
        short r = poll_one(h, POLLIN | POLLOUT);
        if (fl >= 0 && (fl & O_ACCMODE) == O_RDONLY) {
            f |= (r & POLLIN ? MHS_R : 0) | (r & (POLLHUP | POLLERR) ? MHS_REOF | MHS_WEOF : MHS_W);
        } else {
            f |= (r & POLLOUT ? MHS_W : 0) | (r & (POLLHUP | POLLERR) ? MHS_REOF | MHS_WEOF : 0);
        }
    } else {
        short r = poll_one(h, POLLIN | POLLPRI | POLLOUT);
        f |= (r & POLLIN ? MHS_R : 0) | (r & POLLPRI ? MHS_PRI : 0) | (r & POLLOUT ? MHS_W : 0);
        if (r & (POLLHUP | POLLERR))
            f |= MHS_REOF | MHS_WEOF;
    }
    *flags = f;
    return 0;
}

int64_t mhs_wait(const int *h, const int *kind, const uint8_t *want, int n, int64_t ms)
{
    (void)kind;
    struct pollfd stack[64], *p = n <= 64 ? stack : malloc(sizeof *p * (size_t)n);
    if (!p)
        return -12;
    for (int i = 0; i < n; i++) {
        short ev = (want[i] & MHS_R ? POLLIN : 0) | (want[i] & MHS_W ? POLLOUT : 0) | (want[i] & MHS_PRI ? POLLPRI : 0);
#if defined(POLLRDHUP)
        if (want[i] & MHS_R)
            ev |= POLLRDHUP;
#endif
        p[i].fd = h[i];
        p[i].events = ev;
        p[i].revents = 0;
    }
    int t = ms < 0 ? -1 : ms > INT_MAX ? INT_MAX : (int)ms;
    int rc = poll(p, (nfds_t)n, t);
    if (p != stack)
        free(p);
    if (rc < 0 && errno != EINTR)
        return fail();
    return rc < 0 ? 0 : rc;
}

#endif
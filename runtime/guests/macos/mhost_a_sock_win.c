/**
 * @file mhost_a_sock_win.c
 * @brief mhost_a_sock.h over Winsock 2. A guest socket descriptor holds the SOCKET itself (not a CRT descriptor), and
 * the layer routes its reads, writes, duplicates and closes here. What Winsock lacks is answered as xnu answers the
 * nearest case: AF_UNIX exists only as SOCK_STREAM (a datagram AF_UNIX socket is EPROTONOSUPPORT), socketpair is a
 * pair of loopback TCP or UDP sockets the layer reports with AF_UNIX's unnamed address, SCM_RIGHTS cannot pass
 * descriptors (EINVAL, as an inet socket answers control data), there are no peer credentials (ENOTSUP), MSG_DONTWAIT
 * is a non-blocking mode set around the one call, and only sockets can be waited for (WSAPoll); pipes and files are
 * looked at and slept on in short steps.
 */
#if defined(_WIN32)

#include "mac_priv.h"
#include "mhost_a_sock.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <afunix.h>
#include <windows.h>

#include <errno.h>
#include <io.h>
#include <string.h>

static int64_t wsa_errno(int e)
{
    switch (e) {
    case WSAEINTR: return -4;
    case WSAEBADF: return -9;
    case WSAEACCES: return -13;
    case WSAEFAULT: return -14;
    case WSAEINVAL: return -22;
    case WSAEMFILE: return -24;
    case WSAEWOULDBLOCK: return -35;
    case WSAEINPROGRESS: return -36;
    case WSAEALREADY: return -37;
    case WSAENOTSOCK: return -38;
    case WSAEDESTADDRREQ: return -39;
    case WSAEMSGSIZE: return -40;
    case WSAEPROTOTYPE: return -41;
    case WSAENOPROTOOPT: return -42;
    case WSAEPROTONOSUPPORT: return -43;
    case WSAESOCKTNOSUPPORT: return -44;
    case WSAEOPNOTSUPP: return -102;
    case WSAEPFNOSUPPORT:
    case WSAEAFNOSUPPORT: return -47;
    case WSAEADDRINUSE: return -48;
    case WSAEADDRNOTAVAIL: return -49;
    case WSAENETDOWN: return -50;
    case WSAENETUNREACH: return -51;
    case WSAENETRESET: return -52;
    case WSAECONNABORTED: return -53;
    case WSAECONNRESET: return -54;
    case WSAENOBUFS: return -55;
    case WSAEISCONN: return -56;
    case WSAENOTCONN: return -57;
    case WSAESHUTDOWN: return -32;
    case WSAETIMEDOUT: return -60;
    case WSAECONNREFUSED: return -61;
    case WSAENAMETOOLONG: return -63;
    case WSAEHOSTDOWN: return -64;
    case WSAEHOSTUNREACH: return -65;
    default: return -22;
    }
}

static int64_t fail(void) { return wsa_errno(WSAGetLastError()); }

static bool started(void)
{
    static int state;
    if (!state) {
        WSADATA d;
        state = WSAStartup(MAKEWORD(2, 2), &d) == 0 ? 1 : -1;
    }
    return state > 0;
}

static SOCKET S_(int h) { return (SOCKET)(uintptr_t)(unsigned)h; }

static int host_domain(int d) { return d == 1 ? AF_UNIX : d == 2 ? AF_INET : d == 30 ? AF_INET6 : -1; }

static int host_type(int t) { return t == 1 ? SOCK_STREAM : t == 2 ? SOCK_DGRAM : t == 3 ? SOCK_RAW : t == 5 ? SOCK_SEQPACKET : -1; }

static int64_t to_host(const mhs_addr *a, struct sockaddr_storage *ss, int *len)
{
    memset(ss, 0, sizeof *ss);
    if (a->family == 1) {
        struct sockaddr_un *u = (struct sockaddr_un *)ss;
        size_t n = strlen(a->path);
        if (n >= sizeof u->sun_path)
            return -63;
        u->sun_family = AF_UNIX;
        memcpy(u->sun_path, a->path, n + 1);
        *len = (int)(offsetof(struct sockaddr_un, sun_path) + n + 1);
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
    return 0;
}

static void from_host(const struct sockaddr_storage *ss, int len, mhs_addr *a)
{
    memset(a, 0, sizeof *a);
    if (len < 2)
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
        size_t n = (size_t)len > off ? (size_t)len - off : 0;
        if (n > sizeof u->sun_path)
            n = sizeof u->sun_path;
        size_t k = strnlen(u->sun_path, n);
        if (k >= sizeof a->path)
            k = sizeof a->path - 1;
        memcpy(a->path, u->sun_path, k);
    }
}

static int64_t handle_of(SOCKET s)
{
    if (s == INVALID_SOCKET)
        return fail();
    SetHandleInformation((HANDLE)s, HANDLE_FLAG_INHERIT, 0);
    return (int64_t)(int)(uintptr_t)s;
}

int64_t mhs_socket(int domain, int type, int proto)
{
    int d = host_domain(domain), t = host_type(type);
    if (d < 0)
        return -47;
    if (t < 0 || (d == AF_UNIX && t != SOCK_STREAM))
        return -43;
    if (!started())
        return -55;
    return handle_of(WSASocketW(d, t, d == AF_UNIX ? 0 : proto, NULL, 0, WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT));
}

int64_t mhs_socketpair(int type, int h[2])
{
    int t = host_type(type);
    if (t != SOCK_STREAM && t != SOCK_DGRAM)
        return -43;
    if (!started())
        return -55;
    struct sockaddr_in a;
    int len = sizeof a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    SOCKET l = socket(AF_INET, t, 0), c = socket(AF_INET, t, 0), s = INVALID_SOCKET;
    if (l == INVALID_SOCKET || c == INVALID_SOCKET)
        goto bad;
    if (bind(l, (struct sockaddr *)&a, sizeof a) != 0 || getsockname(l, (struct sockaddr *)&a, &len) != 0)
        goto bad;
    if (t == SOCK_STREAM) {
        if (listen(l, 1) != 0 || connect(c, (struct sockaddr *)&a, sizeof a) != 0)
            goto bad;
        s = accept(l, NULL, NULL);
        closesocket(l);
        l = INVALID_SOCKET;
        if (s == INVALID_SOCKET)
            goto bad;
    } else {
        struct sockaddr_in b;
        int bl = sizeof b;
        memset(&b, 0, sizeof b);
        b.sin_family = AF_INET;
        b.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (bind(c, (struct sockaddr *)&b, sizeof b) != 0 || getsockname(c, (struct sockaddr *)&b, &bl) != 0)
            goto bad;
        if (connect(c, (struct sockaddr *)&a, sizeof a) != 0 || connect(l, (struct sockaddr *)&b, sizeof b) != 0)
            goto bad;
        s = l;
        l = INVALID_SOCKET;
    }
    h[0] = (int)handle_of(c);
    h[1] = (int)handle_of(s);
    return 0;
bad:;
    int64_t e = fail();
    if (l != INVALID_SOCKET)
        closesocket(l);
    if (c != INVALID_SOCKET)
        closesocket(c);
    if (s != INVALID_SOCKET)
        closesocket(s);
    return e;
}

int64_t mhs_bind(int h, const mhs_addr *a)
{
    struct sockaddr_storage ss;
    int len;
    int64_t e = to_host(a, &ss, &len);
    if (e)
        return e;
    return bind(S_(h), (struct sockaddr *)&ss, len) == 0 ? 0 : fail();
}

int64_t mhs_connect(int h, const mhs_addr *a)
{
    struct sockaddr_storage ss;
    int len;
    int64_t e = to_host(a, &ss, &len);
    if (e)
        return e;
    if (connect(S_(h), (struct sockaddr *)&ss, len) == 0)
        return 0;
    int64_t r = fail();
    return r == -35 ? -36 : r;
}

int64_t mhs_listen(int h, int backlog) { return listen(S_(h), backlog) == 0 ? 0 : fail(); }

int64_t mhs_accept(int h, mhs_addr *peer)
{
    struct sockaddr_storage ss;
    int len = sizeof ss;
    memset(&ss, 0, sizeof ss);
    SOCKET s = accept(S_(h), (struct sockaddr *)&ss, &len);
    int64_t r = handle_of(s);
    if (r >= 0)
        from_host(&ss, len, peer);
    return r;
}

int64_t mhs_name(int h, bool peer, mhs_addr *out)
{
    struct sockaddr_storage ss;
    int len = sizeof ss;
    memset(&ss, 0, sizeof ss);
    int rc = peer ? getpeername(S_(h), (struct sockaddr *)&ss, &len) : getsockname(S_(h), (struct sockaddr *)&ss, &len);
    if (rc != 0)
        return fail();
    from_host(&ss, len, out);
    return 0;
}

int64_t mhs_shutdown(int h, int how) { return shutdown(S_(h), how == 0 ? SD_RECEIVE : how == 1 ? SD_SEND : SD_BOTH) == 0 ? 0 : fail(); }

static bool set_nb(int h, bool on)
{
    u_long v = on;
    return ioctlsocket(S_(h), FIONBIO, &v) == 0;
}

int64_t mhs_send(int h, const mh_iov *v, int n, const mhs_addr *to, const int *fds, int nfds, int flags)
{
    (void)fds;
    if (nfds > 0)
        return -22;
    struct sockaddr_storage ss;
    int len = 0;
    if (to) {
        int64_t e = to_host(to, &ss, &len);
        if (e)
            return e;
    }
    WSABUF stack[16], *b = n <= 16 ? stack : malloc(sizeof *b * (size_t)n);
    if (!b)
        return -12;
    for (int i = 0; i < n; i++) {
        b[i].buf = v[i].base;
        b[i].len = v[i].len > 0x7fffffff ? 0x7fffffff : (ULONG)v[i].len;
    }
    bool nb = (flags & 0x80) != 0;
    if (nb)
        set_nb(h, true);
    DWORD sent = 0;
    int rc = WSASendTo(S_(h), b, (DWORD)n, &sent, (flags & 1 ? MSG_OOB : 0) | (flags & 4 ? MSG_DONTROUTE : 0), to ? (struct sockaddr *)&ss : NULL,
                       to ? len : 0, NULL, NULL);
    int64_t r = rc == 0 ? (int64_t)sent : fail();
    if (nb)
        set_nb(h, false);
    if (b != stack)
        free(b);
    return r;
}

int64_t mhs_recv(int h, mh_iov *v, int n, mhs_addr *from, int *fds, int *nfds, int flags, int *out_flags)
{
    (void)fds;
    *nfds = 0;
    struct sockaddr_storage ss;
    int len = sizeof ss;
    memset(&ss, 0, sizeof ss);
    WSABUF stack[16], *b = n <= 16 ? stack : malloc(sizeof *b * (size_t)n);
    if (!b)
        return -12;
    for (int i = 0; i < n; i++) {
        b[i].buf = v[i].base;
        b[i].len = v[i].len > 0x7fffffff ? 0x7fffffff : (ULONG)v[i].len;
    }
    bool nb = (flags & 0x80) != 0;
    if (nb)
        set_nb(h, true);
    DWORD got = 0, hf = (flags & 1 ? MSG_OOB : 0) | (flags & 2 ? MSG_PEEK : 0) | (flags & 0x40 ? MSG_WAITALL : 0);
    int rc = WSARecvFrom(S_(h), b, (DWORD)n, &got, &hf, (struct sockaddr *)&ss, &len, NULL, NULL);
    int64_t r;
    *out_flags = 0;
    if (rc == 0) {
        r = (int64_t)got;
    } else if (WSAGetLastError() == WSAEMSGSIZE) {
        r = 0;
        for (int i = 0; i < n; i++)
            r += b[i].len;
        *out_flags |= 0x10;
    } else {
        r = fail();
    }
    if (nb)
        set_nb(h, false);
    if (b != stack)
        free(b);
    if (r >= 0 && from)
        from_host(&ss, len, from);
    return r;
}

static bool opt_of(int opt, int *level, int *name)
{
    switch (opt) {
    case MHS_OPT_REUSEADDR: *level = SOL_SOCKET; *name = SO_REUSEADDR; return true;
    case MHS_OPT_KEEPALIVE: *level = SOL_SOCKET; *name = SO_KEEPALIVE; return true;
    case MHS_OPT_DONTROUTE: *level = SOL_SOCKET; *name = SO_DONTROUTE; return true;
    case MHS_OPT_BROADCAST: *level = SOL_SOCKET; *name = SO_BROADCAST; return true;
    case MHS_OPT_OOBINLINE: *level = SOL_SOCKET; *name = SO_OOBINLINE; return true;
    case MHS_OPT_SNDBUF: *level = SOL_SOCKET; *name = SO_SNDBUF; return true;
    case MHS_OPT_RCVBUF: *level = SOL_SOCKET; *name = SO_RCVBUF; return true;
    case MHS_OPT_ERROR: *level = SOL_SOCKET; *name = SO_ERROR; return true;
    case MHS_OPT_TCP_NODELAY: *level = IPPROTO_TCP; *name = TCP_NODELAY; return true;
#if defined(TCP_MAXSEG)
    case MHS_OPT_TCP_MAXSEG: *level = IPPROTO_TCP; *name = TCP_MAXSEG; return true;
#endif
#if defined(TCP_KEEPIDLE)
    case MHS_OPT_TCP_KEEPIDLE: *level = IPPROTO_TCP; *name = TCP_KEEPIDLE; return true;
#endif
#if defined(TCP_KEEPINTVL)
    case MHS_OPT_TCP_KEEPINTVL: *level = IPPROTO_TCP; *name = TCP_KEEPINTVL; return true;
#endif
#if defined(TCP_KEEPCNT)
    case MHS_OPT_TCP_KEEPCNT: *level = IPPROTO_TCP; *name = TCP_KEEPCNT; return true;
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

int64_t mhs_setint(int h, int opt, int value)
{
    int level, name;
    if (!opt_of(opt, &level, &name))
        return opt == MHS_OPT_RCVLOWAT || opt == MHS_OPT_REUSEPORT || opt == MHS_OPT_TCP_NOTSENT_LOWAT ? 0 : -42;
    return setsockopt(S_(h), level, name, (const char *)&value, sizeof value) == 0 ? 0 : fail();
}

int64_t mhs_getint(int h, int opt, int *value)
{
    if (opt == MHS_OPT_NREAD) {
        u_long n = 0;
        if (ioctlsocket(S_(h), FIONREAD, &n) != 0)
            return fail();
        *value = (int)n;
        return 0;
    }
    if (opt == MHS_OPT_NWRITE) {
        *value = 0;
        return 0;
    }
    int level, name;
    if (!opt_of(opt, &level, &name))
        return -42;
    int n = sizeof *value;
    *value = 0;
    if (getsockopt(S_(h), level, name, (char *)value, &n) != 0)
        return fail();
    if (opt == MHS_OPT_ERROR && *value)
        *value = (int)-wsa_errno(*value);
    return 0;
}

int64_t mhs_settimeo(int h, bool send, int64_t us)
{
    DWORD ms = us <= 0 ? 0 : us / 1000 > 0x7fffffff ? 0x7fffffff : (DWORD)((us + 999) / 1000);
    return setsockopt(S_(h), SOL_SOCKET, send ? SO_SNDTIMEO : SO_RCVTIMEO, (const char *)&ms, sizeof ms) == 0 ? 0 : fail();
}

int64_t mhs_setlinger(int h, bool on, int seconds)
{
    struct linger l = { (u_short)(on ? 1 : 0), (u_short)seconds };
    return setsockopt(S_(h), SOL_SOCKET, SO_LINGER, (const char *)&l, sizeof l) == 0 ? 0 : fail();
}

int64_t mhs_membership(int h, bool v6, bool join, const uint8_t *req, uint32_t len)
{
    if (!v6) {
        struct ip_mreq m;
        if (len < sizeof m)
            return -22;
        memcpy(&m, req, sizeof m);
        return setsockopt(S_(h), IPPROTO_IP, join ? IP_ADD_MEMBERSHIP : IP_DROP_MEMBERSHIP, (const char *)&m, sizeof m) == 0 ? 0 : fail();
    }
    struct ipv6_mreq m;
    if (len < sizeof m)
        return -22;
    memcpy(&m, req, sizeof m);
    return setsockopt(S_(h), IPPROTO_IPV6, join ? IPV6_ADD_MEMBERSHIP : IPV6_DROP_MEMBERSHIP, (const char *)&m, sizeof m) == 0 ? 0 : fail();
}

int64_t mhs_peercred(int h, uint32_t *pid, uint32_t *uid, uint32_t *gid)
{
    (void)h;
    *pid = *uid = *gid = 0;
    return -45;
}

int64_t mhs_close(int h) { return closesocket(S_(h)) == 0 ? 0 : fail(); }

int64_t mhs_dup(int h)
{
    WSAPROTOCOL_INFOW info;
    if (WSADuplicateSocketW(S_(h), GetCurrentProcessId(), &info) != 0)
        return fail();
    return handle_of(WSASocketW(FROM_PROTOCOL_INFO, FROM_PROTOCOL_INFO, FROM_PROTOCOL_INFO, &info, 0, WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT));
}

int64_t mhs_read(int h, void *buf, size_t n)
{
    int k = recv(S_(h), buf, n > 0x7fffffff ? 0x7fffffff : (int)n, 0);
    return k < 0 ? fail() : k;
}

int64_t mhs_write(int h, const void *buf, size_t n)
{
    int k = send(S_(h), buf, n > 0x7fffffff ? 0x7fffffff : (int)n, 0);
    return k < 0 ? fail() : k;
}

int64_t mhs_disconnect(int h)
{
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_UNSPEC;
    connect(S_(h), (struct sockaddr *)&a, sizeof a);
    return 0;
}

int64_t mhs_describe(int h, int *domain, int *type, bool *listening, bool *connected, bool *fifo)
{
    (void)h;
    *domain = *type = 0;
    *listening = *connected = *fifo = false;
    return 0;
}

int64_t mhs_now_ms(void) { return (int64_t)GetTickCount64(); }

static int sock_type(int h)
{
    int t = 0, n = sizeof t;
    getsockopt(S_(h), SOL_SOCKET, SO_TYPE, (char *)&t, &n);
    return t;
}

int64_t mhs_ready(int h, int kind, uint32_t *flags)
{
    uint32_t f = 0;
    if (kind == MHS_KIND_SOCKET) {
        WSAPOLLFD p = { S_(h), POLLRDNORM | POLLRDBAND | POLLWRNORM, 0 };
        if (WSAPoll(&p, 1, 0) > 0) {
            f |= (p.revents & POLLRDNORM ? MHS_R : 0) | (p.revents & POLLRDBAND ? MHS_PRI : 0) | (p.revents & POLLWRNORM ? MHS_W : 0) |
                 (p.revents & POLLERR ? MHS_ERR : 0);
            if (p.revents & POLLHUP)
                f |= MHS_REOF | MHS_WEOF;
            if ((f & MHS_R) && sock_type(h) == SOCK_STREAM) {
                char c;
                set_nb(h, true);
                if (recv(S_(h), &c, 1, MSG_PEEK) == 0)
                    f |= MHS_REOF;
                set_nb(h, false);
            }
        }
    } else if (kind == MHS_KIND_PIPE) {
        HANDLE ph = (HANDLE)_get_osfhandle(h);
        DWORD avail = 0;
        if (PeekNamedPipe(ph, NULL, 0, NULL, &avail, NULL))
            f |= (avail ? MHS_R : 0) | MHS_W;
        else
            f |= MHS_REOF | MHS_WEOF;
    } else {
        f = MHS_R | MHS_W;
    }
    *flags = f;
    return 0;
}

int64_t mhs_wait(const int *h, const int *kind, const uint8_t *want, int n, int64_t ms)
{
    WSAPOLLFD stack[64], *p = n <= 64 ? stack : malloc(sizeof *p * (size_t)(n ? n : 1));
    if (!p)
        return -12;
    int m = 0;
    for (int i = 0; i < n; i++) {
        if (kind[i] != MHS_KIND_SOCKET)
            continue;
        p[m].fd = S_(h[i]);
        p[m].events = (SHORT)((want[i] & MHS_R ? POLLRDNORM : 0) | (want[i] & MHS_W ? POLLWRNORM : 0) | (want[i] & MHS_PRI ? POLLRDBAND : 0));
        p[m].revents = 0;
        m++;
    }
    int t = ms < 0 ? 50 : ms > 50 ? 50 : (int)ms;
    int rc = 0;
    if (m && m == n)
        rc = WSAPoll(p, (ULONG)m, t);
    else if (m)
        rc = WSAPoll(p, (ULONG)m, t < 10 ? t : 10);
    else
        Sleep((DWORD)(t < 10 ? t : 10));
    if (p != stack)
        free(p);
    return rc < 0 ? fail() : rc;
}

#endif

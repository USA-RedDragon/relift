/**
 * @file hostnet_win.c
 * @brief Sockets on a Windows host over Winsock. socketpair gives a Windows
 * AF_UNIX stream pair, or for datagram and seqpacket types a pair of UDP
 * sockets connected to each other on 127.0.0.1 (Windows AF_UNIX has no
 * datagram type). Internet sockets are nonblocking underneath the guest
 * wait layer, including those watched by WSAEventSelect.
 */
#include "hostio.h"

#if defined(_WIN32)

#include <winsock2.h>
#include <ws2tcpip.h>
#include <afunix.h>
#include <io.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

static INIT_ONCE g_wsa_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK wsa_start(PINIT_ONCE once, PVOID param, PVOID *ctx)
{
    (void)once;
    (void)param;
    (void)ctx;
    WSADATA d;
    return WSAStartup(MAKEWORD(2, 2), &d) == 0;
}

static int linux_error(int code)
{
    switch (code) {
    case 0: return 0;
    case WSAEINTR: return -L_EINTR;
    case WSAEACCES: return -L_EACCES;
    case WSAEFAULT: return -L_EFAULT;
    case WSAEINPROGRESS: return -L_EINPROGRESS;
    case WSAEALREADY: return -L_EALREADY;
    case WSAEDESTADDRREQ: return -L_EDESTADDRREQ;
    case WSAEPROTOTYPE: return -L_EPROTOTYPE;
    case WSAENOPROTOOPT: return -L_ENOPROTOOPT;
    case WSAEPROTONOSUPPORT: return -L_EPROTONOSUPPORT;
    case WSAESOCKTNOSUPPORT: return -L_ESOCKTNOSUPPORT;
    case WSAEADDRINUSE: return -L_EADDRINUSE;
    case WSAEADDRNOTAVAIL: return -L_EADDRNOTAVAIL;
    case WSAENETDOWN: return -L_ENETDOWN;
    case WSAENETUNREACH: return -L_ENETUNREACH;
    case WSAENETRESET: return -L_ENETRESET;
    case WSAEISCONN: return -L_EISCONN;
    case WSAETIMEDOUT: return -L_ETIMEDOUT;
    case WSAECONNREFUSED: return -L_ECONNREFUSED;
    case WSAEHOSTDOWN: return -L_EHOSTDOWN;
    case WSAEHOSTUNREACH: return -L_EHOSTUNREACH;
    case WSAEOPNOTSUPP: return -L_ENOTSUP;
    case WSAEWOULDBLOCK: return -L_EAGAIN;
    case WSAECONNRESET: return -L_ECONNRESET;
    case WSAECONNABORTED: return -L_ECONNABORTED;
    case WSAENOTCONN: return -L_ENOTCONN;
    case WSAESHUTDOWN:
    case WSAEDISCON: return -L_EPIPE;
    case WSAEMSGSIZE: return -L_EMSGSIZE;
    case WSAENOBUFS: return -L_ENOBUFS;
    case WSAEINVAL: return -L_EINVAL;
    case WSAENOTSOCK: return -L_ENOTSOCK;
    case WSAEAFNOSUPPORT: return -L_EAFNOSUPPORT;
    case WSAEMFILE: return -L_EMFILE;
    default: return -L_EIO;
    }
}

static int64_t wsa_error(void)
{
    return linux_error(WSAGetLastError());
}

static int64_t adopt(SOCKET s, bool nonblock)
{
    u_long on = 1;
    int64_t fd = ioctlsocket(s, FIONBIO, &on) ? wsa_error() : hio_win_adopt_socket((uintptr_t)s);
    if (fd < 0) {
        closesocket(s);
        return fd;
    }
    int64_t rc = hio_set_nonblock((int)fd, nonblock);
    if (rc < 0) {
        hio_close((int)fd);
        return rc;
    }
    return fd;
}

static void udp_reset(SOCKET s, BOOL enabled)
{
    DWORD got = 0;
    WSAIoctl(s, _WSAIOW(IOC_VENDOR, 12), &enabled, sizeof enabled, NULL, 0, &got, NULL, NULL);
}

static int socket_type(SOCKET s)
{
    int type = 0, n = sizeof type;
    return getsockopt(s, SOL_SOCKET, SO_TYPE, (char *)&type, &n) ? 0 : type;
}

int64_t hio_socket(int domain, int type, int protocol)
{
    int family = domain == 1 ? AF_UNIX : domain == 2 ? AF_INET : domain == 10 ? AF_INET6 : AF_UNSPEC;
    if (family == AF_UNSPEC)
        return -L_EAFNOSUPPORT;
    int kind = type & 15;
    if (kind != SOCK_STREAM && (kind != SOCK_DGRAM || family == AF_UNIX))
        return -L_ESOCKTNOSUPPORT;
    if (protocol && (family == AF_UNIX || protocol != (kind == SOCK_STREAM ? IPPROTO_TCP : IPPROTO_UDP)))
        return -L_EPROTONOSUPPORT;
    if (!InitOnceExecuteOnce(&g_wsa_once, wsa_start, NULL, NULL))
        return -L_EAFNOSUPPORT;
    SOCKET s = socket(family, kind, protocol);
    if (s == INVALID_SOCKET)
        return wsa_error();
    if (family == AF_INET6) {
        int off = 0;
        if (setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, (const char *)&off, sizeof off)) {
            int64_t rc = wsa_error();
            closesocket(s);
            return rc;
        }
    }
    if (kind == SOCK_DGRAM)
        udp_reset(s, FALSE);
    return adopt(s, (type & L_O_NONBLOCK) != 0);
}

static int64_t finish_pair(SOCKET a, SOCKET b, int sv[2], bool nonblock)
{
    int64_t fa = adopt(a, nonblock);
    if (fa < 0) {
        closesocket(b);
        return fa;
    }
    int64_t fb = adopt(b, nonblock);
    if (fb < 0) {
        hio_close((int)fa);
        return fb;
    }
    sv[0] = (int)fa;
    sv[1] = (int)fb;
    return 0;
}

static int64_t unix_pair(int sv[2], bool nonblock)
{
    char dir[MAX_PATH];
    DWORD n = GetTempPathA(sizeof dir, dir);
    if (n == 0 || n >= sizeof dir)
        return -L_ENOMEM;
    struct sockaddr_un un;
    memset(&un, 0, sizeof un);
    un.sun_family = AF_UNIX;
    static volatile LONG counter;
    if (snprintf(un.sun_path, sizeof un.sun_path, "%srlsp%lu_%lu_%ld", dir, GetCurrentProcessId(), GetTickCount(),
                 (long)InterlockedIncrement(&counter)) >= (int)sizeof un.sun_path)
        return -L_ENAMETOOLONG;
    SOCKET l = socket(AF_UNIX, SOCK_STREAM, 0), c = INVALID_SOCKET, a = INVALID_SOCKET;
    int64_t rc = -L_EAFNOSUPPORT;
    if (l == INVALID_SOCKET)
        return wsa_error();
    if (bind(l, (struct sockaddr *)&un, sizeof un) != 0 || listen(l, 1) != 0) {
        rc = wsa_error();
        goto done;
    }
    c = socket(AF_UNIX, SOCK_STREAM, 0);
    if (c == INVALID_SOCKET || connect(c, (struct sockaddr *)&un, sizeof un) != 0) {
        rc = wsa_error();
        goto done;
    }
    a = accept(l, NULL, NULL);
    if (a == INVALID_SOCKET) {
        rc = wsa_error();
        goto done;
    }
    DeleteFileA(un.sun_path);
    closesocket(l);
    return finish_pair(c, a, sv, nonblock);
done:
    DeleteFileA(un.sun_path);
    if (c != INVALID_SOCKET)
        closesocket(c);
    closesocket(l);
    return rc;
}

static int64_t udp_pair(int sv[2], bool nonblock)
{
    SOCKET a = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP), b = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    int64_t rc = -L_EIO;
    if (a == INVALID_SOCKET || b == INVALID_SOCKET) {
        rc = wsa_error();
        goto fail;
    }
    struct sockaddr_in x, y;
    memset(&x, 0, sizeof x);
    x.sin_family = AF_INET;
    x.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    y = x;
    int len = sizeof x;
    if (bind(a, (struct sockaddr *)&x, sizeof x) != 0 || bind(b, (struct sockaddr *)&y, sizeof y) != 0 ||
        getsockname(a, (struct sockaddr *)&x, &len) != 0 || getsockname(b, (struct sockaddr *)&y, &len) != 0 ||
        connect(a, (struct sockaddr *)&y, sizeof y) != 0 || connect(b, (struct sockaddr *)&x, sizeof x) != 0) {
        rc = wsa_error();
        goto fail;
    }
    udp_reset(a, FALSE);
    udp_reset(b, FALSE);
    return finish_pair(a, b, sv, nonblock);
fail:
    if (a != INVALID_SOCKET)
        closesocket(a);
    if (b != INVALID_SOCKET)
        closesocket(b);
    return rc;
}

int64_t hio_socketpair(int domain, int type, int protocol, int sv[2])
{
    (void)protocol;
    if (domain != 1)
        return -L_EAFNOSUPPORT;
    if (!InitOnceExecuteOnce(&g_wsa_once, wsa_start, NULL, NULL))
        return -L_EAFNOSUPPORT;
    switch (type & 0xf) {
    case 1:
        return unix_pair(sv, (type & L_O_NONBLOCK) != 0);
    case 2:
        return udp_pair(sv, (type & L_O_NONBLOCK) != 0);
    case 5: {
        int64_t rc = udp_pair(sv, (type & L_O_NONBLOCK) != 0);
        if (rc < 0)
            return rc;
        rc = hio_win_seq_pair(sv);
        if (rc < 0) {
            hio_close(sv[0]);
            hio_close(sv[1]);
        }
        return rc;
    }
    default:
        return -L_ESOCKTNOSUPPORT;
    }
}

static int address(struct sockaddr_storage *out, const uint8_t *addr, uint32_t len)
{
    uint16_t family;
    if (len < 2)
        return -L_EINVAL;
    memcpy(&family, addr, 2);
    if (family == 1) {
        struct sockaddr_un *un = (struct sockaddr_un *)out;
        if (len <= 2 || !addr[2])
            return -L_EAFNOSUPPORT;
        if (len - 2 > sizeof un->sun_path)
            return -L_EINVAL;
        if (len - 2 == sizeof un->sun_path && !memchr(addr + 2, 0, len - 2))
            return -L_ENAMETOOLONG;
        memset(out, 0, sizeof *out);
        un->sun_family = AF_UNIX;
        memcpy(un->sun_path, addr + 2, len - 2);
        return sizeof *un;
    }
    if (family != 2 && family != 10)
        return -L_EAFNOSUPPORT;
    if (len < (family == 2 ? 16u : 24u))
        return -L_EINVAL;
    memset(out, 0, sizeof *out);
    int size = family == 2 ? 16 : 28;
    memcpy(out, addr, len < (uint32_t)size ? len : (uint32_t)size);
    out->ss_family = family == 2 ? AF_INET : AF_INET6;
    return size;
}

static void guest_address(struct sockaddr_storage *in, uint8_t *addr, uint32_t *len)
{
    uint32_t size = in->ss_family == AF_INET6 ? 28 : in->ss_family == AF_INET ? 16 : 0;
    if (in->ss_family == AF_UNIX) {
        const struct sockaddr_un *un = (const struct sockaddr_un *)in;
        size_t n = strnlen(un->sun_path, sizeof un->sun_path);
        size = 2 + (uint32_t)n + (n && n < sizeof un->sun_path);
    } else {
        in->ss_family = size == 28 ? 10 : 2;
    }
    if (addr && len && size)
        memcpy(addr, in, *len < size ? *len : size);
    if (len)
        *len = size;
}

int64_t hio_bind(int h, const uint8_t *addr, uint32_t len)
{
    uintptr_t sk;
    if (!hio_win_socket(h, &sk))
        return -L_ENOTSOCK;
    struct sockaddr_storage sa;
    int n = address(&sa, addr, len);
    if (n < 0)
        return n;
    if (sa.ss_family == AF_UNIX)
        return bind(sk, (struct sockaddr *)&sa, n) ? wsa_error() : 0;
    int reuse = 0, size = sizeof reuse;
    if (getsockopt(sk, SOL_SOCKET, SO_REUSEADDR, (char *)&reuse, &size))
        return wsa_error();
    int type = socket_type(sk);
    if (type == SOCK_DGRAM && !reuse) {
        int on = 1;
        if (setsockopt(sk, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char *)&on, sizeof on))
            return wsa_error();
    }
    if (!bind(sk, (struct sockaddr *)&sa, n))
        return 0;
    int err = WSAGetLastError();
    return err == WSAEACCES && reuse ? -L_EADDRINUSE : linux_error(err);
}

int64_t hio_connect(int h, const uint8_t *addr, uint32_t len)
{
    uintptr_t sk;
    if (!hio_win_socket(h, &sk))
        return -L_ENOTSOCK;
    struct sockaddr_storage sa;
    int n = address(&sa, addr, len);
    if (n < 0)
        return n;
    if (!connect(sk, (struct sockaddr *)&sa, n)) {
        if (socket_type(sk) == SOCK_DGRAM)
            udp_reset(sk, TRUE);
        return 0;
    }
    int err = WSAGetLastError();
    if (err != WSAEWOULDBLOCK)
        return linux_error(err);
    if (hio_get_status_flags(h) & L_O_NONBLOCK)
        return -L_EINPROGRESS;
    DWORD ms = 0;
    int ms_len = sizeof ms;
    if (getsockopt(sk, SOL_SOCKET, SO_SNDTIMEO, (char *)&ms, &ms_len))
        return wsa_error();
    if (!hio_win_socket_ready(sk, L_POLLOUT, ms ? (int64_t)ms * 1000000 : -1))
        return ms ? -L_EINPROGRESS : wsa_error();
    int size = sizeof err;
    return getsockopt(sk, SOL_SOCKET, SO_ERROR, (char *)&err, &size) ? wsa_error() : linux_error(err);
}

int64_t hio_listen(int h, int backlog)
{
    uintptr_t sk;
    if (!hio_win_socket(h, &sk))
        return -L_ENOTSOCK;
    return listen(sk, backlog < 0 ? SOMAXCONN : backlog) ? wsa_error() : 0;
}

int64_t hio_accept(int h, uint8_t *addr, uint32_t *len, bool nonblock)
{
    uintptr_t sk;
    if (!hio_win_socket(h, &sk))
        return -L_ENOTSOCK;
    struct sockaddr_storage sa = { 0 };
    int n = sizeof sa;
    SOCKET client = accept(sk, (struct sockaddr *)&sa, &n);
    if (client == INVALID_SOCKET)
        return wsa_error();
    guest_address(&sa, addr, len);
    int64_t fd = adopt(client, nonblock);
    if (fd >= 0) {
        int reuse = hio_win_tcp_reuse(h, NULL);
        hio_win_tcp_reuse((int)fd, &reuse);
    }
    return fd;
}

int64_t hio_sockname(int h, bool peer, uint8_t *addr, uint32_t *len)
{
    uintptr_t sk;
    if (!hio_win_socket(h, &sk))
        return -L_ENOTSOCK;
    struct sockaddr_storage sa = { 0 };
    int n = sizeof sa;
    if (hio_win_seq(h)) {
        sa.ss_family = AF_UNIX;
        guest_address(&sa, addr, len);
        return 0;
    }
    int rc = peer ? getpeername(sk, (struct sockaddr *)&sa, &n) : getsockname(sk, (struct sockaddr *)&sa, &n);
    if (rc)
        return wsa_error();
    guest_address(&sa, addr, len);
    return 0;
}

int64_t hio_shutdown(int h, int how)
{
    uintptr_t sk;
    if (!hio_win_socket(h, &sk))
        return -L_ENOTSOCK;
    if (how < 0 || how > 2)
        return -L_EINVAL;
    if (hio_win_seq(h))
        return hio_win_seq_shutdown(h, how);
    return shutdown((SOCKET)sk, how == 0 ? SD_RECEIVE : how == 1 ? SD_SEND : SD_BOTH) != 0 ? wsa_error() : 0;
}

int64_t hio_sendmsg(int h, const hio_msg *m, uint32_t flags)
{
    uintptr_t sk;
    if (!hio_win_socket(h, &sk))
        return -L_ENOTSOCK;
    if (m->nrights)
        return -L_ENOTSUP;
    if (hio_win_seq(h))
        return flags & 1 ? -L_ENOTSUP : hio_win_seq_send(h, m->data, m->len);
    int hf = (flags & 1 ? MSG_OOB : 0) | (flags & 4 ? MSG_DONTROUTE : 0);
    int len = (int)(m->len > INT_MAX ? INT_MAX : m->len);
    const char *data = len ? m->data : "";
    int r;
    if (m->name && m->namelen) {
        struct sockaddr_storage sa;
        int n = address(&sa, m->name, m->namelen);
        if (n < 0)
            return n;
        r = sendto(sk, data, len, hf, (struct sockaddr *)&sa, n);
    } else {
        r = send(sk, data, len, hf);
    }
    return r < 0 ? wsa_error() : r;
}

int64_t hio_recvmsg(int h, hio_msg *m, uint32_t flags)
{
    uintptr_t sk;
    if (!hio_win_socket(h, &sk))
        return -L_ENOTSOCK;
    if (hio_win_seq(h))
        return flags & 1 ? -L_ENOTSUP : hio_win_seq_recv(h, m, flags);
    int hf = (flags & 2 ? MSG_PEEK : 0) | (flags & 1 ? MSG_OOB : 0);
    struct sockaddr_storage sa = { 0 };
    int n = sizeof sa;
    int len = (int)(m->len > INT_MAX ? INT_MAX : m->len);
    char empty;
    char *data = len ? m->data : &empty;
    char *full = NULL;
    if ((flags & 0x20) && len < 65536 && socket_type(sk) == SOCK_DGRAM) {
        full = malloc(65536);
        if (!full)
            return -L_ENOMEM;
        data = full;
        len = 65536;
    }
    int r = m->name ? recvfrom(sk, data, len, hf, (struct sockaddr *)&sa, &n) : recv(sk, data, len, hf);
    m->flags = 0;
    if (r < 0) {
        int err = WSAGetLastError();
        free(full);
        if (err == WSAECONNRESET && socket_type(sk) == SOCK_DGRAM) {
            struct sockaddr_storage peer;
            int size = sizeof peer;
            return getpeername(sk, (struct sockaddr *)&peer, &size) ? -L_EAGAIN : -L_ECONNREFUSED;
        }
        if (err != WSAEMSGSIZE)
            return linux_error(err);
        m->flags = 0x20;
        r = len;
    } else if (full) {
        if ((size_t)r > m->len)
            m->flags = 0x20;
        if (m->len)
            memcpy(m->data, full, (size_t)r < m->len ? (size_t)r : m->len);
        free(full);
    }
    m->nrights = 0;
    guest_address(&sa, m->name, &m->namelen);
    return r;
}

static bool option(int level, int name, int *hl, int *hn)
{
    static const int sol[] = {
        [1] = SO_DEBUG, [2] = SO_REUSEADDR, [3] = SO_TYPE, [4] = SO_ERROR,
        [5] = SO_DONTROUTE, [6] = SO_BROADCAST, [7] = SO_SNDBUF, [8] = SO_RCVBUF,
        [9] = SO_KEEPALIVE, [10] = SO_OOBINLINE, [13] = SO_LINGER,
        [20] = SO_RCVTIMEO, [21] = SO_SNDTIMEO, [30] = SO_ACCEPTCONN,
    };
    *hl = level == 1 ? SOL_SOCKET : level == 41 ? IPPROTO_IPV6 : level;
    if (level == 1 && name > 0 && (size_t)name < sizeof sol / sizeof *sol)
        *hn = sol[name];
    else if (level == 6 && name == 1)
        *hn = TCP_NODELAY;
    else if (level == 41 && name == 26)
        *hn = IPV6_V6ONLY;
    else if (level == 0 && (name == 1 || name == 2))
        *hn = name == 1 ? IP_TOS : IP_TTL;
    else
        return false;
    return *hn != 0;
}

int64_t hio_setsockopt(int h, int level, int name, const void *val, uint32_t len)
{
    uintptr_t sk;
    if (!hio_win_socket(h, &sk))
        return -L_ENOTSOCK;
    int hl, hn;
    if (!option(level, name, &hl, &hn))
        return -L_ENOPROTOOPT;
    if (len < 4)
        return -L_EINVAL;
    if (level == 1 && name == 2 && socket_type(sk) == SOCK_STREAM) {
        int reuse;
        memcpy(&reuse, val, sizeof reuse);
        hio_win_tcp_reuse(h, &reuse);
        return 0;
    }
    DWORD ms;
    struct linger linger;
    if (level == 1 && (name == 20 || name == 21)) {
        int64_t tv[2];
        if (len < sizeof tv)
            return -L_EINVAL;
        memcpy(tv, val, sizeof tv);
        if (tv[0] < 0 || tv[0] > UINT32_MAX / 1000 || tv[1] < 0 || tv[1] >= 1000000)
            return -L_EINVAL;
        int64_t millis = tv[0] * 1000 + (tv[1] + 999) / 1000;
        if (millis > UINT32_MAX)
            return -L_EINVAL;
        ms = (DWORD)millis;
        val = &ms;
    } else if (level == 1 && name == 13) {
        int pair[2];
        if (len < sizeof pair)
            return -L_EINVAL;
        memcpy(pair, val, sizeof pair);
        linger.l_onoff = pair[0] != 0;
        linger.l_linger = (u_short)pair[1];
        val = &linger;
    }
    return setsockopt(sk, hl, hn, val, 4) ? wsa_error() : 0;
}

int64_t hio_getsockopt(int h, int level, int name, void *val, uint32_t *len)
{
    uintptr_t sk;
    if (!hio_win_socket(h, &sk))
        return -L_ENOTSOCK;
    if (level == 1 && (name == 3 || name == 38 || name == 39) && hio_win_seq(h)) {
        int value = name == 3 ? 5 : name == 39 ? 1 : 0;
        if (*len > sizeof value)
            *len = sizeof value;
        memcpy(val, &value, *len);
        return 0;
    }
    if (level == 1 && (name == 38 || name == 39)) {
        WSAPROTOCOL_INFOW info;
        int n = sizeof info;
        if (getsockopt(sk, SOL_SOCKET, SO_PROTOCOL_INFOW, (char *)&info, &n))
            return wsa_error();
        int value = name == 38 ? info.iProtocol : info.iAddressFamily == AF_INET6 ? 10 : info.iAddressFamily;
        if (*len > sizeof value)
            *len = sizeof value;
        memcpy(val, &value, *len);
        return 0;
    }
    int hl, hn;
    if (!option(level, name, &hl, &hn))
        return -L_ENOPROTOOPT;
    int value = 0, n = sizeof value;
    if (level == 1 && name == 2 && socket_type(sk) == SOCK_STREAM)
        value = hio_win_tcp_reuse(h, NULL);
    else if (getsockopt(sk, hl, hn, (char *)&value, &n))
        return wsa_error();
    int64_t tv[2];
    int pair[2];
    const void *src = &value;
    uint32_t size = sizeof value;
    if (level == 1 && (name == 20 || name == 21)) {
        tv[0] = (DWORD)value / 1000;
        tv[1] = ((DWORD)value % 1000) * 1000;
        src = tv;
        size = sizeof tv;
    } else if (level == 1 && name == 13) {
        struct linger linger;
        memcpy(&linger, &value, sizeof linger);
        pair[0] = linger.l_onoff;
        pair[1] = linger.l_linger;
        src = pair;
        size = sizeof pair;
    } else if (level == 1 && name == 4) {
        value = -linux_error(value);
    }
    if (*len > size)
        *len = size;
    memcpy(val, src, *len);
    return 0;
}

#endif

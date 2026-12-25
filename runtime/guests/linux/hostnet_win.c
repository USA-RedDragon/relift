/**
 * @file hostnet_win.c
 * @brief Sockets on a Windows host over Winsock. socketpair gives a Windows
 * AF_UNIX stream pair, or for datagram and seqpacket types a pair of UDP
 * sockets connected to each other on 127.0.0.1 (Windows AF_UNIX has no
 * datagram type). Every other socket call still reports that the family is
 * not supported.
 */
#include "hostio.h"

#if defined(_WIN32)

#include <winsock2.h>
#include <afunix.h>
#include <io.h>
#include <stdio.h>
#include <string.h>
#include <windows.h>

int64_t hio_socket(int domain, int type, int protocol)
{
    (void)domain;
    (void)type;
    (void)protocol;
    return -L_EAFNOSUPPORT;
}

static INIT_ONCE g_wsa_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK wsa_start(PINIT_ONCE once, PVOID param, PVOID *ctx)
{
    (void)once;
    (void)param;
    (void)ctx;
    WSADATA d;
    return WSAStartup(MAKEWORD(2, 2), &d) == 0;
}

static int64_t wsa_error(void)
{
    switch (WSAGetLastError()) {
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

static void nonblocking(SOCKET s)
{
    u_long on = 1;
    ioctlsocket(s, FIONBIO, &on);
}

static int64_t finish_pair(SOCKET a, SOCKET b, int sv[2])
{
    nonblocking(a);
    nonblocking(b);
    int64_t fa = hio_win_adopt_socket((uintptr_t)a);
    if (fa < 0) {
        closesocket(a);
        closesocket(b);
        return fa;
    }
    int64_t fb = hio_win_adopt_socket((uintptr_t)b);
    if (fb < 0) {
        hio_close((int)fa);
        closesocket(b);
        return fb;
    }
    sv[0] = (int)fa;
    sv[1] = (int)fb;
    return 0;
}

static int64_t unix_pair(int sv[2])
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
    return finish_pair(c, a, sv);
done:
    DeleteFileA(un.sun_path);
    if (c != INVALID_SOCKET)
        closesocket(c);
    closesocket(l);
    return rc;
}

static void no_udp_reset(SOCKET s)
{
    DWORD off = 0, got = 0;
    WSAIoctl(s, _WSAIOW(IOC_VENDOR, 12), &off, sizeof off, NULL, 0, &got, NULL, NULL);
}

static int64_t udp_pair(int sv[2])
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
    no_udp_reset(a);
    no_udp_reset(b);
    return finish_pair(a, b, sv);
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
        return unix_pair(sv);
    case 2:
    case 5:
        return udp_pair(sv);
    default:
        return -L_ESOCKTNOSUPPORT;
    }
}

int64_t hio_bind(int h, const uint8_t *addr, uint32_t len)
{
    (void)h;
    (void)addr;
    (void)len;
    return -L_ENOTSOCK;
}

int64_t hio_connect(int h, const uint8_t *addr, uint32_t len)
{
    (void)h;
    (void)addr;
    (void)len;
    return -L_ENOTSOCK;
}

int64_t hio_listen(int h, int backlog)
{
    (void)h;
    (void)backlog;
    return -L_ENOTSOCK;
}

int64_t hio_accept(int h, uint8_t *addr, uint32_t *len, bool nonblock)
{
    (void)h;
    (void)addr;
    (void)len;
    (void)nonblock;
    return -L_ENOTSOCK;
}

int64_t hio_sockname(int h, bool peer, uint8_t *addr, uint32_t *len)
{
    (void)h;
    (void)peer;
    (void)addr;
    (void)len;
    return -L_ENOTSOCK;
}

int64_t hio_shutdown(int h, int how)
{
    uintptr_t sk;
    if (!hio_win_socket(h, &sk))
        return -L_ENOTSOCK;
    return shutdown((SOCKET)sk, how == 0 ? SD_RECEIVE : how == 1 ? SD_SEND : SD_BOTH) != 0 ? wsa_error() : 0;
}

int64_t hio_sendmsg(int h, const hio_msg *m, uint32_t flags)
{
    uintptr_t sk;
    if (!hio_win_socket(h, &sk))
        return -L_ENOTSOCK;
    (void)flags;
    if (m->name && m->namelen)
        return -L_EAFNOSUPPORT;
    if (m->nrights > 0)
        return -L_ENOTSUP;
    int r = send((SOCKET)sk, m->data, (int)(m->len > 0x7fffffffu ? 0x7fffffffu : m->len), 0);
    return r < 0 ? wsa_error() : r;
}

int64_t hio_recvmsg(int h, hio_msg *m, uint32_t flags)
{
    uintptr_t sk;
    if (!hio_win_socket(h, &sk))
        return -L_ENOTSOCK;
    int hf = (flags & 2) ? MSG_PEEK : 0;
    m->nrights = 0;
    m->namelen = 0;
    m->flags = 0;
    int r = recv((SOCKET)sk, m->data, (int)(m->len > 0x7fffffffu ? 0x7fffffffu : m->len), hf);
    if (r < 0 && WSAGetLastError() == WSAEMSGSIZE) {
        m->flags = 0x20;
        return (int64_t)m->len;
    }
    return r < 0 ? wsa_error() : r;
}

int64_t hio_setsockopt(int h, int level, int name, const void *val, uint32_t len)
{
    (void)h;
    (void)level;
    (void)name;
    (void)val;
    (void)len;
    return -L_ENOTSOCK;
}

int64_t hio_getsockopt(int h, int level, int name, void *val, uint32_t *len)
{
    (void)h;
    (void)level;
    (void)name;
    (void)val;
    (void)len;
    return -L_ENOTSOCK;
}

#endif

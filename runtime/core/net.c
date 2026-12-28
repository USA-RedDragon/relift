/**
 * @file net.c
 * @brief Host IPv4 sockets, see relift/net.h: BSD sockets on POSIX hosts,
 * Winsock on Windows.
 */
#include <relift/net.h>

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <ipifcons.h>
#include "hostlib.h"
typedef SOCKET host_sock;
#define BAD_SOCK INVALID_SOCKET
#define close_sock closesocket
typedef int sock_len;
static bool would_block(void)
{
    int e = WSAGetLastError();
    return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS;
}
static bool net_start(void)
{
    static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
    static bool ok;
    BOOL pending;
    if (InitOnceBeginInitialize(&once, 0, &pending, NULL) && pending) {
        WSADATA w;
        ok = WSAStartup(MAKEWORD(2, 2), &w) == 0;
        InitOnceComplete(&once, 0, NULL);
    }
    return ok;
}
static bool set_nonblock(host_sock s)
{
    u_long on = 1;
    return ioctlsocket(s, FIONBIO, &on) == 0;
}
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int host_sock;
#define BAD_SOCK (-1)
#define close_sock close
typedef socklen_t sock_len;
static bool would_block(void) { return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINPROGRESS; }
static bool net_start(void) { return true; }
static bool set_nonblock(host_sock s)
{
    int fl = fcntl(s, F_GETFL, 0);
    return fl >= 0 && fcntl(s, F_SETFL, fl | O_NONBLOCK) == 0 && fcntl(s, F_SETFD, FD_CLOEXEC) == 0;
}
#endif

#if defined(MSG_NOSIGNAL)
#define SEND_FLAGS MSG_NOSIGNAL
#else
#define SEND_FLAGS 0
#endif

struct rl_net_sock {
    host_sock fd;
#ifdef _WIN32
    bool opened_udp;
#endif
#if defined(__linux__)
    uint32_t tx_index, tx_ip;
#endif
};

static struct sockaddr_in to_sa(uint32_t ip, uint16_t port)
{
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons(port);
    sa.sin_addr.s_addr = htonl(ip);
    return sa;
}

rl_net_sock *rl_net_udp_open(int *error)
{
    if (!net_start()) {
        *error = EIO;
        return NULL;
    }
#ifdef _WIN32
    host_sock fd = WSASocketW(AF_INET, SOCK_DGRAM, IPPROTO_UDP, NULL, 0, WSA_FLAG_NO_HANDLE_INHERIT);
    if (fd == BAD_SOCK) {
        switch (WSAGetLastError()) {
        case WSAEACCES: *error = EACCES; break;
        case WSAEMFILE: *error = EMFILE; break;
        case WSAENOBUFS: *error = ENOBUFS; break;
        default: *error = EIO; break;
        }
        return NULL;
    }
#else
#ifdef SOCK_CLOEXEC
    host_sock fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, IPPROTO_UDP);
#else
    host_sock fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
#endif
    if (fd == BAD_SOCK) {
        *error = errno;
        return NULL;
    }
#ifndef SOCK_CLOEXEC
    if (fcntl(fd, F_SETFD, FD_CLOEXEC) < 0) {
        *error = errno;
        close_sock(fd);
        return NULL;
    }
#endif
#endif
    rl_net_sock *s = malloc(sizeof *s);
    if (!s) {
        *error = ENOMEM;
        close_sock(fd);
        return NULL;
    }
    *s = (rl_net_sock){ .fd = fd };
#ifdef _WIN32
    s->opened_udp = true;
#endif
    return s;
}

bool rl_net_bind(rl_net_sock *s, uint32_t ip, uint16_t port, int *error)
{
    struct sockaddr_in sa = to_sa(ip, port);
    if (bind(s->fd, (struct sockaddr *)&sa, sizeof sa) == 0)
        return true;
    if (error) {
#ifdef _WIN32
        switch (WSAGetLastError()) {
        case WSAEACCES: *error = EACCES; break;
        case WSAEADDRINUSE: *error = EADDRINUSE; break;
        case WSAEADDRNOTAVAIL: *error = EADDRNOTAVAIL; break;
        case WSAEINVAL: *error = EINVAL; break;
        case WSAENOBUFS: *error = ENOBUFS; break;
        default: *error = EIO; break;
        }
#else
        *error = errno;
#endif
    }
    return false;
}

#ifdef _WIN32
static int translate_socket_error(int error)
{
    switch (error) {
    case 0: return 0;
    case WSAEACCES: return EACCES;
    case WSAEADDRINUSE: return EADDRINUSE;
    case WSAEADDRNOTAVAIL: return EADDRNOTAVAIL;
    case WSAEAFNOSUPPORT: return EAFNOSUPPORT;
    case WSAEALREADY: return EALREADY;
    case WSAECONNABORTED: return ECONNABORTED;
    case WSAECONNREFUSED: return ECONNREFUSED;
    case WSAECONNRESET: return ECONNRESET;
    case WSAEDESTADDRREQ: return EDESTADDRREQ;
    case WSAEHOSTUNREACH: return EHOSTUNREACH;
    case WSAEINPROGRESS: return EINPROGRESS;
    case WSAEINTR: return EINTR;
    case WSAEINVAL: return EINVAL;
    case WSAEISCONN: return EISCONN;
    case WSAEMFILE: return EMFILE;
    case WSAEMSGSIZE: return EMSGSIZE;
    case WSAENETDOWN: return ENETDOWN;
    case WSAENETRESET: return ENETRESET;
    case WSAENETUNREACH: return ENETUNREACH;
    case WSAENOBUFS: return ENOBUFS;
    case WSAENOTCONN: return ENOTCONN;
    case WSAENOTSOCK: return ENOTSOCK;
    case WSAEOPNOTSUPP: return EOPNOTSUPP;
    case WSAETIMEDOUT: return ETIMEDOUT;
    case WSAEWOULDBLOCK: return EAGAIN;
    default: return EIO;
    }
}
#endif

static int socket_error(void)
{
#ifdef _WIN32
    return translate_socket_error(WSAGetLastError());
#else
    return errno;
#endif
}

static rl_net_sock *wrap(host_sock fd, int *error)
{
    if (fd == BAD_SOCK) {
        if (error)
            *error = socket_error();
        return NULL;
    }
    if (!set_nonblock(fd)) {
        if (error)
            *error = socket_error();
        close_sock(fd);
        return NULL;
    }
#if defined(SO_NOSIGPIPE)
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
    rl_net_sock *s = malloc(sizeof *s);
    if (!s) {
        if (error)
            *error = ENOMEM;
        close_sock(fd);
        return NULL;
    }
    *s = (rl_net_sock){ .fd = fd };
    return s;
}

rl_net_sock *rl_net_open_nonblocking(bool datagram, int *error)
{
    if (!net_start()) {
        *error = EIO;
        return NULL;
    }
    int type = datagram ? SOCK_DGRAM : SOCK_STREAM;
#ifdef _WIN32
    host_sock fd = WSASocketW(AF_INET, type, 0, NULL, 0, WSA_FLAG_NO_HANDLE_INHERIT);
#else
    host_sock fd = socket(AF_INET, type, 0);
#endif
    rl_net_sock *s = wrap(fd, error);
#ifdef _WIN32
    if (s)
        s->opened_udp = datagram;
#endif
    return s;
}

int rl_net_listen(rl_net_sock *s, int backlog)
{
    return listen(s->fd, backlog) == 0 ? 0 : socket_error();
}

int rl_net_connect(rl_net_sock *s, uint32_t ip, uint16_t port)
{
    struct sockaddr_in sa = to_sa(ip, port);
    if (connect(s->fd, (struct sockaddr *)&sa, sizeof sa) == 0)
        return 0;
    int error = socket_error();
#ifdef _WIN32
    if (error == EAGAIN)
        return EINPROGRESS;
#endif
    return error;
}

static void reuse(host_sock fd)
{
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, (const char *)&one, sizeof one);
}

static rl_net_sock *bound(int type, uint32_t ip, uint16_t port)
{
    if (!net_start())
        return NULL;
    host_sock fd = socket(AF_INET, type, 0);
    if (fd == BAD_SOCK)
        return NULL;
    reuse(fd);
    if (type == SOCK_DGRAM) {
        int one = 1;
        setsockopt(fd, SOL_SOCKET, SO_BROADCAST, (const char *)&one, sizeof one);
    }
    struct sockaddr_in sa = to_sa(ip, port);
    if (bind(fd, (struct sockaddr *)&sa, sizeof sa) != 0) {
        close_sock(fd);
        return NULL;
    }
    return wrap(fd, NULL);
}

rl_net_sock *rl_net_udp(uint32_t ip, uint16_t port) { return bound(SOCK_DGRAM, ip, port); }

static bool udp_iface(rl_net_sock *s, const rl_net_iface *iface)
{
#if defined(__linux__)
    if (setsockopt(s->fd, SOL_SOCKET, SO_BINDTODEVICE, iface->name, (socklen_t)strlen(iface->name) + 1) != 0) {
        s->tx_index = iface->index;
        s->tx_ip = iface->ip;
    }
    return true;
#elif defined(__APPLE__)
    unsigned int index = iface->index;
    return setsockopt(s->fd, IPPROTO_IP, IP_BOUND_IF, &index, sizeof index) == 0;
#elif defined(_WIN32)
    DWORD index = htonl(iface->index);
    return setsockopt(s->fd, IPPROTO_IP, IP_UNICAST_IF, (const char *)&index, sizeof index) == 0;
#else
    (void)s;
    (void)iface;
    return false;
#endif
}

rl_net_sock *rl_net_udp_iface(uint32_t ip, uint16_t port, const rl_net_iface *iface)
{
    if (!iface || !iface->index)
        return NULL;
    rl_net_sock *s = rl_net_udp(ip, port);
    if (s && !udp_iface(s, iface)) {
        rl_net_close(s);
        return NULL;
    }
    return s;
}

rl_net_sock *rl_net_tcp_listen(uint32_t ip, uint16_t port, int backlog)
{
    rl_net_sock *s = bound(SOCK_STREAM, ip, port);
    if (s && rl_net_listen(s, backlog) != 0) {
        rl_net_close(s);
        return NULL;
    }
    return s;
}

static void no_delay(host_sock fd)
{
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof one);
}

rl_net_sock *rl_net_tcp_connect(uint32_t local_ip, uint32_t ip, uint16_t port)
{
    if (!net_start())
        return NULL;
    host_sock fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd == BAD_SOCK)
        return NULL;
    if (local_ip) {
        struct sockaddr_in la = to_sa(local_ip, 0);
        if (bind(fd, (struct sockaddr *)&la, sizeof la) != 0) {
            close_sock(fd);
            return NULL;
        }
    }
    no_delay(fd);
    rl_net_sock *s = wrap(fd, NULL);
    if (!s)
        return NULL;
    int error = rl_net_connect(s, ip, port);
    if (error && error != EAGAIN && error != EWOULDBLOCK && error != EINPROGRESS) {
        rl_net_close(s);
        return NULL;
    }
    return s;
}

rl_net_sock *rl_net_accept(rl_net_sock *s, uint32_t *ip, uint16_t *port, int *error)
{
    struct sockaddr_in sa;
    sock_len len = sizeof sa;
    host_sock fd = accept(s->fd, (struct sockaddr *)&sa, &len);
    rl_net_sock *accepted = wrap(fd, error);
    if (!accepted)
        return NULL;
    if (ip)
        *ip = ntohl(sa.sin_addr.s_addr);
    if (port)
        *port = ntohs(sa.sin_port);
    return accepted;
}

rl_net_sock *rl_net_tcp_accept(rl_net_sock *s, uint32_t *ip, uint16_t *port)
{
    rl_net_sock *accepted = rl_net_accept(s, ip, port, NULL);
    if (accepted)
        no_delay(accepted->fd);
    return accepted;
}

int rl_net_error(rl_net_sock *s)
{
    int e = 0;
    sock_len len = sizeof e;
    if (getsockopt(s->fd, SOL_SOCKET, SO_ERROR, (char *)&e, &len) != 0)
        return -1;
    return e;
}

int rl_net_pending_error(rl_net_sock *s)
{
    int error = rl_net_error(s);
#ifdef _WIN32
    if (error >= 0)
        error = translate_socket_error(error);
#endif
    return error;
}

static long result(long n) { return n >= 0 ? n : (would_block() ? RL_NET_AGAIN : RL_NET_FAILED); }

static long transfer_result(long n, int *error)
{
    if (error)
        *error = n < 0 ? socket_error() : 0;
    return result(n);
}

long rl_net_send_error(rl_net_sock *s, const void *data, size_t len, bool urgent, int *error)
{
    return transfer_result((long)send(s->fd, (const char *)data, (int)len, SEND_FLAGS | (urgent ? MSG_OOB : 0)), error);
}

long rl_net_send(rl_net_sock *s, const void *data, size_t len)
{
    return rl_net_send_error(s, data, len, false, NULL);
}

long rl_net_sendto_error(rl_net_sock *s, const void *data, size_t len, uint32_t ip, uint16_t port, int *error)
{
    struct sockaddr_in sa = to_sa(ip, port);
#if defined(__linux__)
    if (s->tx_index) {
        struct iovec iov = { .iov_base = (void *)data, .iov_len = len };
        union {
            struct cmsghdr align;
            unsigned char bytes[CMSG_SPACE(sizeof(struct in_pktinfo))];
        } control = {0};
        struct msghdr msg = { .msg_name = &sa, .msg_namelen = sizeof sa, .msg_iov = &iov, .msg_iovlen = 1,
                              .msg_control = control.bytes, .msg_controllen = sizeof control.bytes };
        struct cmsghdr *hdr = CMSG_FIRSTHDR(&msg);
        hdr->cmsg_level = IPPROTO_IP;
        hdr->cmsg_type = IP_PKTINFO;
        hdr->cmsg_len = CMSG_LEN(sizeof(struct in_pktinfo));
        struct in_pktinfo pkt = { .ipi_ifindex = (int)s->tx_index, .ipi_spec_dst.s_addr = htonl(s->tx_ip) };
        memcpy(CMSG_DATA(hdr), &pkt, sizeof pkt);
        return transfer_result((long)sendmsg(s->fd, &msg, SEND_FLAGS), error);
    }
#endif
    return transfer_result((long)sendto(s->fd, (const char *)data, (int)len, SEND_FLAGS,
                                        (struct sockaddr *)&sa, sizeof sa), error);
}

long rl_net_sendto(rl_net_sock *s, const void *data, size_t len, uint32_t ip, uint16_t port)
{
    return rl_net_sendto_error(s, data, len, ip, port, NULL);
}

long rl_net_recv_error(rl_net_sock *s, void *buf, size_t cap, bool urgent, bool peek, int *error)
{
    int flags = (urgent ? MSG_OOB : 0) | (peek ? MSG_PEEK : 0);
    return transfer_result((long)recv(s->fd, (char *)buf, (int)cap, flags), error);
}

long rl_net_recv(rl_net_sock *s, void *buf, size_t cap)
{
    return rl_net_recv_error(s, buf, cap, false, false, NULL);
}

long rl_net_recvfrom_error(rl_net_sock *s, void *buf, size_t cap, uint32_t *ip, uint16_t *port, int *error)
{
    struct sockaddr_in sa;
    sock_len len = sizeof sa;
    memset(&sa, 0, sizeof sa);
    long n = transfer_result((long)recvfrom(s->fd, (char *)buf, (int)cap, 0, (struct sockaddr *)&sa, &len), error);
    if (n >= 0) {
        if (ip)
            *ip = ntohl(sa.sin_addr.s_addr);
        if (port)
            *port = ntohs(sa.sin_port);
    }
    return n;
}

long rl_net_recvfrom(rl_net_sock *s, void *buf, size_t cap, uint32_t *ip, uint16_t *port)
{
    return rl_net_recvfrom_error(s, buf, cap, ip, port, NULL);
}

int rl_net_name(rl_net_sock *s, bool peer, uint32_t *ip, uint16_t *port)
{
    struct sockaddr_in sa;
    sock_len len = sizeof sa;
    int result = peer ? getpeername(s->fd, (struct sockaddr *)&sa, &len)
                      : getsockname(s->fd, (struct sockaddr *)&sa, &len);
    if (result != 0) {
        int error = socket_error();
#ifdef _WIN32
        if (peer || !s->opened_udp || error != EINVAL)
            return error;
        sa = to_sa(0, 0);
#else
        return error;
#endif
    }
    if (ip)
        *ip = ntohl(sa.sin_addr.s_addr);
    if (port)
        *port = ntohs(sa.sin_port);
    return 0;
}

bool rl_net_local(rl_net_sock *s, uint32_t *ip, uint16_t *port)
{
    return rl_net_name(s, false, ip, port) == 0;
}

int rl_net_poll(rl_net_sock *const *socks, const uint8_t *events, uint8_t *revents, int n, int timeout_ms)
{
#if defined(_WIN32)
    WSAPOLLFD fds[64];
#else
    struct pollfd fds[64];
#endif
    if (n > 64)
        n = 64;
    for (int i = 0; i < n; i++) {
        fds[i].fd = socks[i] ? socks[i]->fd : BAD_SOCK;
        fds[i].events = (short)((events[i] & RL_NET_IN ? POLLIN : 0) | (events[i] & RL_NET_OUT ? POLLOUT : 0));
        fds[i].revents = 0;
    }
#if defined(_WIN32)
    int r = n ? WSAPoll(fds, (ULONG)n, timeout_ms) : (Sleep((DWORD)timeout_ms), 0);
#else
    int r = poll(fds, (nfds_t)n, timeout_ms);
#endif
    for (int i = 0; i < n; i++) {
        short re = fds[i].revents;
        revents[i] = (uint8_t)((re & POLLIN ? RL_NET_IN : 0) | (re & POLLOUT ? RL_NET_OUT : 0) |
                               (re & (POLLERR | POLLHUP | POLLNVAL) ? RL_NET_ERR : 0));
    }
    return r < 0 ? -1 : r;
}

int rl_net_shutdown_write(rl_net_sock *s)
{
#ifdef _WIN32
    return shutdown(s->fd, SD_SEND) == 0 ? 0 : socket_error();
#else
    return shutdown(s->fd, SHUT_WR) == 0 ? 0 : socket_error();
#endif
}

void rl_net_close(rl_net_sock *s)
{
    if (!s)
        return;
    close_sock(s->fd);
    free(s);
}

#if defined(_WIN32)
static IP_ADAPTER_ADDRESSES *ipv4_adapters(void)
{
    HMODULE dll = rl_hostlib_system32(L"iphlpapi.dll");
    if (!dll)
        return NULL;
    typedef ULONG(WINAPI *get_adapters_fn)(ULONG, ULONG, PVOID, PIP_ADAPTER_ADDRESSES, PULONG);
    get_adapters_fn get_adapters = (get_adapters_fn)(uintptr_t)rl_hostlib_sym(dll, "GetAdaptersAddresses");
    IP_ADAPTER_ADDRESSES *list = NULL;
    ULONG size = 15 * 1024;
    ULONG ret = ERROR_BUFFER_OVERFLOW;
    for (int i = 0; get_adapters && ret == ERROR_BUFFER_OVERFLOW && i < 3; i++) {
        free(list);
        list = malloc(size);
        if (!list)
            break;
        ret = get_adapters(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
                           NULL, list, &size);
    }
    FreeLibrary(dll);
    if (ret != NO_ERROR) {
        free(list);
        return NULL;
    }
    return list;
}
#endif

int rl_net_ifaces(rl_net_iface *out, int max)
{
    int n = 0;
#if defined(_WIN32)
    IP_ADAPTER_ADDRESSES *all = ipv4_adapters();
    for (IP_ADAPTER_ADDRESSES *a = all; a && n < max; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp || !a->IfIndex)
            continue;
        for (IP_ADAPTER_UNICAST_ADDRESS *u = a->FirstUnicastAddress; u && n < max; u = u->Next) {
            const struct sockaddr *sa = u->Address.lpSockaddr;
            unsigned prefix = u->OnLinkPrefixLength;
            if (!sa || sa->sa_family != AF_INET || prefix > 32)
                continue;
            memset(&out[n], 0, sizeof out[n]);
            strncpy(out[n].name, a->AdapterName, sizeof out[n].name - 1);
            out[n].ip = ntohl(((const struct sockaddr_in *)(const void *)sa)->sin_addr.s_addr);
            out[n].mask = prefix ? UINT32_MAX << (32 - prefix) : 0;
            out[n].loopback = a->IfType == IF_TYPE_SOFTWARE_LOOPBACK;
            out[n].index = a->IfIndex;
            n++;
        }
    }
    free(all);
#else
    struct ifaddrs *all;
    if (getifaddrs(&all) != 0)
        return 0;
    for (struct ifaddrs *a = all; a && n < max; a = a->ifa_next) {
        if (!a->ifa_addr || a->ifa_addr->sa_family != AF_INET || !(a->ifa_flags & IFF_UP) || !a->ifa_netmask)
            continue;
        memset(&out[n], 0, sizeof out[n]);
        strncpy(out[n].name, a->ifa_name, sizeof out[n].name - 1);
        out[n].ip = ntohl(((struct sockaddr_in *)(void *)a->ifa_addr)->sin_addr.s_addr);
        out[n].mask = ntohl(((struct sockaddr_in *)(void *)a->ifa_netmask)->sin_addr.s_addr);
        out[n].loopback = (a->ifa_flags & IFF_LOOPBACK) != 0;
        out[n].index = if_nametoindex(a->ifa_name);
        n++;
    }
    freeifaddrs(all);
#endif
    return n;
}

/** @brief Parses a.b.c.d; false when want is not one. */
static bool parse_ip(const char *want, uint32_t *ip)
{
    struct in_addr a;
    if (inet_pton(AF_INET, want, &a) != 1)
        return false;
    *ip = ntohl(a.s_addr);
    return true;
}

bool rl_net_pick_iface(const char *want, rl_net_iface *out)
{
    rl_net_iface all[32];
    int n = rl_net_ifaces(all, 32);
    uint32_t ip = 0;
    bool by_ip = want && *want && parse_ip(want, &ip);
    for (int i = 0; i < n; i++) {
        bool ok = !want || !*want ? !all[i].loopback : by_ip ? all[i].ip == ip : strcmp(all[i].name, want) == 0;
        if (ok) {
            *out = all[i];
            return true;
        }
    }
    return false;
}

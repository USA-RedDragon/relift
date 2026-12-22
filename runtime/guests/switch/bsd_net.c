/**
 * @file bsd_net.c
 * @brief The descriptor table and in-process loopback behind bsd:u, and the
 * route to the members of a local wireless network, see bsd_net.h. A socket
 * that may reach the network gets a host socket beside its in-process state;
 * every call that reads a socket's state first pumps what the host socket
 * has into it (pump), so the in-process queues stay the one place a receive
 * looks.
 */
#include "bsd_net.h"

#include "hos.h"
#include "ldn.h"

#include <relift/net.h>

#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MAX_FDS 1024
#define MAX_BACKLOG 128
#define STREAM_CAP (256u * 1024u)
#define DGRAM_QUEUE 64
#define DGRAM_MAX 65507u
#define MAX_OPTS 16
#define EPHEMERAL_FIRST 49152u
#define LOOPBACK 0x7f000001u

#define AF_INET 2
#define SOCK_STREAM 1
#define SOCK_DGRAM 2
#define SOCK_RAW 3
#define TYPE_FLAGS 0x20000000u
#define TYPE_EVENTFD 100

/** @brief fcntl's O_NONBLOCK as the console numbers it (Linux's 0x800, not FreeBSD's 4). */
#define FD_NONBLOCK 0x800
#define EFD_SEMAPHORE 0x1
#define EFD_NONBLOCK 0x4

#define SOL_SOCKET 0xffff
#define SO_SNDBUF 0x1001
#define SO_RCVBUF 0x1002
#define SO_ERROR 0x1007
#define SO_TYPE 0x1008

#define F_GETFD 1
#define F_SETFD 2
#define F_GETFL 3
#define F_SETFL 4
#define O_RDWR 2

typedef struct msg {
    bsd_addr from;
    size_t len;
    uint8_t *data;
} msg;

typedef struct sock sock;
struct sock {
    int open;
    int type;
    bool nonblock;
    bool bound;
    bsd_addr local;
    bool listening;
    sock *queue[MAX_BACKLOG];
    int queued;
    int backlog;
    bool connected;
    bsd_addr remote;
    sock *peer;
    bool peer_gone;
    bool eof_in;
    bool shut_wr;
    uint8_t *buf;
    size_t len;
    msg dgrams[DGRAM_QUEUE];
    int ndgrams;
    uint64_t counter;
    bool semaphore;
    struct {
        uint32_t level, name;
        int32_t value;
        bool set;
    } opts[MAX_OPTS];
    /** @brief The host socket that reaches the local network: UDP, a TCP listener, or a TCP connection. */
    void *host;
    /** @brief A TCP connection through host that is not up yet. */
    bool connecting;
    /** @brief A host socket could not be made for this bind; not tried again until the next network. */
    uint32_t host_failed_for;
    uint32_t host_udp_index, host_udp_ip;
    /** @brief SO_ERROR: why a connection through host failed. */
    int32_t so_error;
    /** @brief Traffic through host since the last traffic line: datagrams (or stream writes and reads), bytes, last peers. */
    uint64_t tx_n, tx_b, rx_n, rx_b;
    bsd_addr tx_to, rx_from;
};

struct bsd_net {
    pthread_mutex_t lock;
    bsd_udp_transport udp;
    sock *fds[MAX_FDS];
    uint16_t next_port;
    /** @brief Where pump reads from host sockets, allocated at the first host socket. */
    uint8_t *rx;
    /** @brief When the last traffic lines were logged (monotonic ms). */
    uint64_t traffic_ms;
};

void bsd_addr_pack(uint8_t out[16], bsd_addr a)
{
    memset(out, 0, 16);
    out[0] = 16;
    out[1] = AF_INET;
    out[2] = (uint8_t)(a.port >> 8);
    out[3] = (uint8_t)a.port;
    out[4] = (uint8_t)(a.ip >> 24);
    out[5] = (uint8_t)(a.ip >> 16);
    out[6] = (uint8_t)(a.ip >> 8);
    out[7] = (uint8_t)a.ip;
}

static bool addr_parse(const uint8_t *sa, size_t len, bsd_addr *a, int32_t *err)
{
    if (!sa || len < 8) {
        *err = BSD_EINVAL;
        return false;
    }
    if (sa[1] != AF_INET) {
        *err = BSD_EAFNOSUPPORT;
        return false;
    }
    a->port = (uint16_t)(sa[2] << 8 | sa[3]);
    a->ip = (uint32_t)sa[4] << 24 | (uint32_t)sa[5] << 16 | (uint32_t)sa[6] << 8 | sa[7];
    return true;
}

static bool is_loopback(uint32_t ip) { return ip == 0 || (ip >> 24) == 127; }

/** @brief The local network the process is in: its info, own address and mask, and a number that changes with it. */
typedef struct route {
    bool up;
    ldn_network_info info;
    rl_net_iface iface;
} route;

static route route_now(void)
{
    route r;
    r.up = rl_ldn_route(&r.info, &r.iface);
    return r;
}

/** @brief True for the address of another connected node of the network. */
static bool is_node(const route *r, uint32_t ip)
{
    if (!r->up || ip == r->iface.ip)
        return false;
    for (int i = 0; i < LDN_NODE_MAX; i++)
        if (r->info.ldn.nodes[i].is_connected && r->info.ldn.nodes[i].ipv4 == ip)
            return true;
    return false;
}

/** @brief True for the network's broadcast addresses (its subnet's, or the limited 255.255.255.255). */
static bool is_broadcast(const route *r, uint32_t ip)
{
    return r->up && (ip == 0xffffffffu || ip == (r->iface.ip | ~r->iface.mask));
}

/** @brief The process's own address on the network counts as loopback. */
static bool is_self(uint32_t ip)
{
    route r = route_now();
    return is_loopback(ip) || (r.up && ip == r.iface.ip);
}

static void *udp_open(void *ctx, uint32_t ip, uint16_t port, const rl_net_iface *iface)
{
    (void)ctx;
    return rl_net_udp_iface(ip, port, iface);
}

static long udp_send(void *sock, const void *data, size_t len, uint32_t ip, uint16_t port)
{
    return rl_net_sendto(sock, data, len, ip, port);
}

static long udp_recv(void *sock, void *data, size_t cap, uint32_t *ip, uint16_t *port)
{
    return rl_net_recvfrom(sock, data, cap, ip, port);
}

static void udp_close(void *sock) { rl_net_close(sock); }

bsd_net *bsd_net_new(const bsd_udp_transport *udp)
{
    bsd_net *n = calloc(1, sizeof *n);
    if (!n)
        return NULL;
    pthread_mutex_init(&n->lock, NULL);
    n->next_port = EPHEMERAL_FIRST;
    n->udp = udp ? *udp : (bsd_udp_transport){ NULL, udp_open, udp_send, udp_recv, udp_close };
    return n;
}

static void close_host(bsd_net *n, sock *s)
{
    if (s->host && s->type == SOCK_DGRAM)
        n->udp.close(s->host);
    else
        rl_net_close(s->host);
    s->host = NULL;
}

static void sock_free(bsd_net *n, sock *s)
{
    close_host(n, s);
    free(s->buf);
    for (int i = 0; i < s->ndgrams; i++)
        free(s->dgrams[i].data);
    free(s);
}

static void sock_close(bsd_net *n, sock *s)
{
    if (s->peer) {
        s->peer->peer = NULL;
        s->peer->peer_gone = true;
        s->peer->eof_in = true;
    }
    for (int i = 0; i < s->queued; i++) {
        sock *q = s->queue[i];
        if (q->peer) {
            q->peer->peer = NULL;
            q->peer->peer_gone = true;
            q->peer->eof_in = true;
        }
        sock_free(n, q);
    }
    sock_free(n, s);
}

void bsd_net_free(bsd_net *n)
{
    if (!n)
        return;
    for (int i = 0; i < MAX_FDS; i++) {
        sock *s = n->fds[i];
        if (!s)
            continue;
        for (int j = i; j < MAX_FDS; j++)
            if (n->fds[j] == s)
                n->fds[j] = NULL;
        sock_close(n, s);
    }
    pthread_mutex_destroy(&n->lock);
    free(n->rx);
    free(n);
}

static sock *get(bsd_net *n, int32_t fd)
{
    return fd >= 0 && fd < MAX_FDS ? n->fds[fd] : NULL;
}

static int32_t fail(int32_t *err, int32_t e)
{
    *err = e;
    return -1;
}

static int32_t alloc_fd(bsd_net *n, sock *s)
{
    for (int i = 0; i < MAX_FDS; i++) {
        if (!n->fds[i]) {
            n->fds[i] = s;
            return i;
        }
    }
    return -1;
}

static bool port_taken(bsd_net *n, int type, uint16_t port)
{
    for (int i = 0; i < MAX_FDS; i++) {
        sock *s = n->fds[i];
        if (s && s->bound && s->local.port == port && (s->type == type || type == 0))
            return true;
    }
    return false;
}

static uint16_t ephemeral(bsd_net *n, int type)
{
    for (uint32_t tries = 0; tries < 16384; tries++) {
        uint16_t p = n->next_port++;
        if (n->next_port < EPHEMERAL_FIRST)
            n->next_port = EPHEMERAL_FIRST;
        if (!port_taken(n, type, p))
            return p;
    }
    return 0;
}

static void autobind(bsd_net *n, sock *s)
{
    if (s->bound)
        return;
    s->bound = true;
    s->local.ip = LOOPBACK;
    s->local.port = ephemeral(n, s->type);
}

/** @brief Ends a connection through the host: what is buffered stays readable, then end of file. */
static void host_lost(sock *s, int32_t why)
{
    rl_net_close(s->host);
    s->host = NULL;
    s->peer_gone = true;
    s->eof_in = true;
    if (s->connecting)
        s->so_error = why;
    s->connecting = false;
}

/**
 * @brief Gives a bound UDP socket or TCP listener its host socket while the process is in a local network, and
 * takes it (or a connection's) away when the process left. Lock held.
 */
static void host_sync(bsd_net *n, sock *s, const route *r)
{
    if (!r->up) {
        s->host_failed_for = 0;
        if (s->host && s->type == SOCK_STREAM && !s->listening)
            host_lost(s, BSD_ENETUNREACH);
        close_host(n, s);
        return;
    }
    if (s->type == SOCK_DGRAM && (s->host_udp_index != r->iface.index || s->host_udp_ip != r->iface.ip)) {
        close_host(n, s);
        s->host_failed_for = 0;
        s->host_udp_index = r->iface.index;
        s->host_udp_ip = r->iface.ip;
    }
    if (s->host || !s->bound || s->host_failed_for == r->iface.ip)
        return;
    if (s->type == SOCK_DGRAM)
        s->host = n->udp.open(n->udp.ctx, 0, s->local.port, &r->iface);
    else if (s->type == SOCK_STREAM && s->listening)
        s->host = rl_net_tcp_listen(r->iface.ip, s->local.port, s->backlog);
    else
        return;
    if (!s->host) {
        s->host_failed_for = r->iface.ip;
        rl_log(RL_LOG_WARN, "bsd", "cannot open host port %u for the local network", s->local.port);
    }
}

/** @brief Counts traffic of s through its host socket: sent when out, else received. Lock held. */
static void count(sock *s, bool out, size_t bytes, bsd_addr peer)
{
    if (out) {
        s->tx_n++;
        s->tx_b += bytes;
        s->tx_to = peer;
    } else {
        s->rx_n++;
        s->rx_b += bytes;
        s->rx_from = peer;
    }
}

#define IP4(a) (a) >> 24, (a) >> 16 & 255, (a) >> 8 & 255, (a) & 255

/**
 * @brief Once a second at the debug log level (RELIFT_LOG=debug), logs every socket's traffic with the local network since the last time (one line per
 * socket that had any), so a log shows that and with whom the game talks. Lock held.
 */
static void traffic_report(bsd_net *n)
{
    if (rl_cfg()->log_level > RL_LOG_DEBUG)
        return;
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    uint64_t now = (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u;
    if (now < n->traffic_ms + 1000)
        return;
    n->traffic_ms = now;
    for (int i = 0; i < MAX_FDS; i++) {
        sock *s = n->fds[i];
        if (!s || (!s->tx_n && !s->rx_n))
            continue;
        rl_log(RL_LOG_DEBUG, "bsd",
               "traffic fd %d %s port %u: sent %llu (%llu bytes, last to %u.%u.%u.%u:%u), received %llu (%llu bytes, "
               "last from %u.%u.%u.%u:%u)",
               i, s->type == SOCK_DGRAM ? "udp" : "tcp", s->local.port, (unsigned long long)s->tx_n,
               (unsigned long long)s->tx_b, IP4(s->tx_to.ip), s->tx_to.port, (unsigned long long)s->rx_n,
               (unsigned long long)s->rx_b, IP4(s->rx_from.ip), s->rx_from.port);
        s->tx_n = s->tx_b = s->rx_n = s->rx_b = 0;
    }
}

/** @brief Moves what a socket's host socket has (datagrams, connections, stream bytes) into its in-process state. Lock held. */
static void pump(bsd_net *n, sock *s)
{
    if (s->type != SOCK_DGRAM && s->type != SOCK_STREAM)
        return;
    route r = route_now();
    host_sync(n, s, &r);
    if (!s->host || (!n->rx && !(n->rx = malloc(DGRAM_MAX))))
        return;
    if (s->type == SOCK_DGRAM) {
        uint8_t *buf = n->rx;
        while (s->ndgrams < DGRAM_QUEUE) {
            uint32_t ip;
            uint16_t port;
            long got = n->udp.recv(s->host, buf, DGRAM_MAX, &ip, &port);
            if (got < 0)
                break;
            if (!is_node(&r, ip))
                continue;
            uint8_t *copy = malloc(got ? (size_t)got : 1);
            if (!copy)
                break;
            memcpy(copy, buf, (size_t)got);
            s->dgrams[s->ndgrams++] = (msg){ { ip, port }, (size_t)got, copy };
            count(s, false, (size_t)got, (bsd_addr){ ip, port });
        }
    } else if (s->listening) {
        uint32_t ip;
        uint16_t port;
        rl_net_sock *h;
        while (s->queued < s->backlog && (h = rl_net_tcp_accept(s->host, &ip, &port))) {
            sock *c = is_node(&r, ip) ? calloc(1, sizeof *c) : NULL;
            if (!c) {
                rl_net_close(h);
                continue;
            }
            c->open = 1;
            c->type = SOCK_STREAM;
            c->bound = true;
            c->local = (bsd_addr){ r.iface.ip, s->local.port };
            c->connected = true;
            c->remote = (bsd_addr){ ip, port };
            c->host = h;
            s->queue[s->queued++] = c;
        }
    } else if (s->connected) {
        if (s->connecting) {
            rl_net_sock *one[1] = { s->host };
            uint8_t ev = RL_NET_OUT, rev = 0;
            if (rl_net_poll(one, &ev, &rev, 1, 0) <= 0)
                return;
            if (rl_net_error(s->host) != 0) {
                host_lost(s, BSD_ECONNREFUSED);
                return;
            }
            s->connecting = false;
        }
        uint8_t *buf = n->rx;
        while (!s->eof_in && s->len < STREAM_CAP) {
            size_t room = STREAM_CAP - s->len < DGRAM_MAX ? STREAM_CAP - s->len : DGRAM_MAX;
            long got = rl_net_recv(s->host, buf, room);
            if (got == RL_NET_AGAIN)
                break;
            if (got <= 0) {
                s->eof_in = true;
                if (got < 0)
                    s->peer_gone = true;
                break;
            }
            uint8_t *nb = realloc(s->buf, s->len + (size_t)got);
            if (!nb)
                break;
            s->buf = nb;
            memcpy(s->buf + s->len, buf, (size_t)got);
            s->len += (size_t)got;
            count(s, false, (size_t)got, s->remote);
        }
    }
    traffic_report(n);
}

static int32_t lookup_opt(sock *s, uint32_t level, uint32_t name)
{
    for (int i = 0; i < MAX_OPTS; i++)
        if (s->opts[i].set && s->opts[i].level == level && s->opts[i].name == name)
            return i;
    return -1;
}

int32_t bsd_net_socket(bsd_net *n, uint32_t domain, uint32_t type, uint32_t protocol, int32_t *err)
{
    (void)protocol;
    *err = 0;
    if (domain != AF_INET)
        return fail(err, BSD_EAFNOSUPPORT);
    uint32_t t = type & ~TYPE_FLAGS;
    if (t != SOCK_STREAM && t != SOCK_DGRAM && t != SOCK_RAW)
        return fail(err, BSD_EPROTONOSUPPORT);
    sock *s = calloc(1, sizeof *s);
    if (!s)
        return fail(err, BSD_EMFILE);
    s->open = 1;
    s->type = (int)t;
    pthread_mutex_lock(&n->lock);
    int32_t fd = alloc_fd(n, s);
    pthread_mutex_unlock(&n->lock);
    if (fd < 0) {
        free(s);
        return fail(err, BSD_EMFILE);
    }
    return fd;
}

int32_t bsd_net_eventfd(bsd_net *n, uint64_t initval, uint32_t flags, int32_t *err)
{
    *err = 0;
    sock *s = calloc(1, sizeof *s);
    if (!s)
        return fail(err, BSD_EMFILE);
    s->open = 1;
    s->type = TYPE_EVENTFD;
    s->counter = initval;
    s->semaphore = (flags & EFD_SEMAPHORE) != 0;
    s->nonblock = (flags & EFD_NONBLOCK) != 0;
    pthread_mutex_lock(&n->lock);
    int32_t fd = alloc_fd(n, s);
    pthread_mutex_unlock(&n->lock);
    if (fd < 0) {
        free(s);
        return fail(err, BSD_EMFILE);
    }
    return fd;
}

int32_t bsd_net_close(bsd_net *n, int32_t fd, int32_t *err)
{
    *err = 0;
    pthread_mutex_lock(&n->lock);
    sock *s = get(n, fd);
    if (!s) {
        pthread_mutex_unlock(&n->lock);
        return fail(err, BSD_EBADF);
    }
    n->fds[fd] = NULL;
    if (--s->open == 0)
        sock_close(n, s);
    pthread_mutex_unlock(&n->lock);
    return 0;
}

int32_t bsd_net_duplicate(bsd_net *n, int32_t fd, int32_t *err)
{
    *err = 0;
    pthread_mutex_lock(&n->lock);
    sock *s = get(n, fd);
    int32_t r = -1;
    if (!s) {
        *err = BSD_EBADF;
    } else if ((r = alloc_fd(n, s)) < 0) {
        *err = BSD_EMFILE;
    } else {
        s->open++;
    }
    pthread_mutex_unlock(&n->lock);
    return r;
}

int32_t bsd_net_bind(bsd_net *n, int32_t fd, const uint8_t *sockaddr, size_t len, int32_t *err)
{
    *err = 0;
    bsd_addr a;
    pthread_mutex_lock(&n->lock);
    sock *s = get(n, fd);
    int32_t r = 0;
    if (!s || s->type == TYPE_EVENTFD) {
        r = fail(err, s ? BSD_ENOTSOCK : BSD_EBADF);
    } else if (!addr_parse(sockaddr, len, &a, err)) {
        r = -1;
    } else if (s->bound) {
        r = fail(err, BSD_EINVAL);
    } else if (!is_self(a.ip)) {
        r = fail(err, BSD_EADDRNOTAVAIL);
    } else {
        if (a.port == 0)
            a.port = ephemeral(n, s->type);
        else if (port_taken(n, s->type, a.port))
            r = fail(err, BSD_EADDRINUSE);
        if (r == 0) {
            s->bound = true;
            s->local = a;
        }
    }
    pthread_mutex_unlock(&n->lock);
    return r;
}

int32_t bsd_net_listen(bsd_net *n, int32_t fd, int32_t backlog, int32_t *err)
{
    *err = 0;
    pthread_mutex_lock(&n->lock);
    sock *s = get(n, fd);
    int32_t r = 0;
    if (!s)
        r = fail(err, BSD_EBADF);
    else if (s->type != SOCK_STREAM)
        r = fail(err, BSD_EOPNOTSUPP);
    else if (s->connected)
        r = fail(err, BSD_EINVAL);
    else {
        autobind(n, s);
        s->listening = true;
        s->backlog = backlog < 1 ? 1 : backlog > MAX_BACKLOG ? MAX_BACKLOG : backlog;
    }
    pthread_mutex_unlock(&n->lock);
    return r;
}

static sock *find_listener(bsd_net *n, uint16_t port)
{
    for (int i = 0; i < MAX_FDS; i++) {
        sock *s = n->fds[i];
        if (s && s->listening && s->local.port == port)
            return s;
    }
    return NULL;
}

static sock *find_dgram(bsd_net *n, uint16_t port)
{
    for (int i = 0; i < MAX_FDS; i++) {
        sock *s = n->fds[i];
        if (s && s->type == SOCK_DGRAM && s->bound && s->local.port == port)
            return s;
    }
    return NULL;
}

static bool wait_step(bsd_net *n, bool nonblock);

/** @brief Connects a stream socket to a node of the local network through a host socket. Lock held. */
static int32_t host_connect(bsd_net *n, int32_t fd, sock *s, const route *rt, bsd_addr a, int32_t *err)
{
    rl_net_sock *h = rl_net_tcp_connect(rt->iface.ip, a.ip, a.port);
    if (!h)
        return fail(err, BSD_ECONNREFUSED);
    uint16_t port = 0;
    rl_net_local(h, NULL, &port);
    s->host = h;
    s->connecting = true;
    s->connected = true;
    s->bound = true;
    s->local = (bsd_addr){ rt->iface.ip, port };
    s->remote = a;
    s->so_error = 0;
    if (s->nonblock)
        return fail(err, BSD_EINPROGRESS);
    for (int i = 0; i < 10000; i++) {
        pump(n, s);
        if (!s->connecting)
            break;
        wait_step(n, false);
        if (get(n, fd) != s)
            return fail(err, BSD_EBADF);
    }
    if (s->connecting || !s->host) {
        int32_t e = s->so_error ? s->so_error : BSD_ECONNREFUSED;
        rl_net_close(s->host);
        s->host = NULL;
        s->connecting = false;
        s->connected = false;
        s->peer_gone = false;
        s->eof_in = false;
        return fail(err, e);
    }
    return 0;
}

int32_t bsd_net_connect(bsd_net *n, int32_t fd, const uint8_t *sockaddr, size_t len, int32_t *err)
{
    *err = 0;
    bsd_addr a;
    route rt = route_now();
    pthread_mutex_lock(&n->lock);
    sock *s = get(n, fd);
    int32_t r = 0;
    if (!s || s->type == TYPE_EVENTFD) {
        r = fail(err, s ? BSD_ENOTSOCK : BSD_EBADF);
    } else if (!addr_parse(sockaddr, len, &a, err)) {
        r = -1;
    } else if (s->type == SOCK_STREAM && s->connected) {
        r = fail(err, BSD_EISCONN);
    } else if (s->listening) {
        r = fail(err, BSD_EINVAL);
    } else if (s->type == SOCK_RAW ||
               (!is_self(a.ip) && !is_node(&rt, a.ip) && !(s->type == SOCK_DGRAM && is_broadcast(&rt, a.ip)))) {
        r = fail(err, BSD_ENETUNREACH);
    } else if (s->type == SOCK_STREAM && !is_self(a.ip)) {
        r = host_connect(n, fd, s, &rt, a, err);
    } else if (s->type == SOCK_DGRAM) {
        autobind(n, s);
        s->connected = true;
        s->remote = a;
    } else {
        sock *l = find_listener(n, a.port);
        if (!l || l->queued >= l->backlog) {
            r = fail(err, BSD_ECONNREFUSED);
        } else {
            sock *srv = calloc(1, sizeof *srv);
            if (!srv) {
                r = fail(err, BSD_EMFILE);
            } else {
                autobind(n, s);
                srv->open = 1;
                srv->type = SOCK_STREAM;
                srv->bound = true;
                srv->local.ip = LOOPBACK;
                srv->local.port = a.port;
                srv->connected = true;
                srv->remote = s->local;
                srv->peer = s;
                s->peer = srv;
                s->connected = true;
                s->remote.ip = LOOPBACK;
                s->remote.port = a.port;
                l->queue[l->queued++] = srv;
            }
        }
    }
    pthread_mutex_unlock(&n->lock);
    return r;
}

/** @brief Waits one step for a blocking call; false when the descriptor is nonblocking. */
static bool wait_step(bsd_net *n, bool nonblock)
{
    if (nonblock)
        return false;
    pthread_mutex_unlock(&n->lock);
    hos_sleep_thread(INT64_C(1000000));
    pthread_mutex_lock(&n->lock);
    return true;
}

int32_t bsd_net_accept(bsd_net *n, int32_t fd, uint8_t peer[16], int32_t *err)
{
    *err = 0;
    pthread_mutex_lock(&n->lock);
    int32_t r = -1;
    for (;;) {
        sock *s = get(n, fd);
        if (!s) {
            *err = BSD_EBADF;
            break;
        }
        if (!s->listening) {
            *err = BSD_EINVAL;
            break;
        }
        pump(n, s);
        if (s->queued > 0) {
            sock *c = s->queue[0];
            int32_t nfd = alloc_fd(n, c);
            if (nfd < 0) {
                *err = BSD_EMFILE;
                break;
            }
            memmove(s->queue, s->queue + 1, (size_t)(s->queued - 1) * sizeof s->queue[0]);
            s->queued--;
            c->open = 1;
            bsd_addr_pack(peer, c->remote);
            r = nfd;
            break;
        }
        if (!wait_step(n, s->nonblock)) {
            *err = BSD_EWOULDBLOCK;
            break;
        }
    }
    pthread_mutex_unlock(&n->lock);
    return r;
}

/**
 * @brief Gives a broadcast the process sent to its own datagram sockets on the port, as the console's stack loops
 * it back; the copy the host's stack loops back is dropped by pump, which takes datagrams only from other nodes.
 * Lock held.
 */
static void loop_broadcast(bsd_net *n, sock *from, const route *r, const void *data, size_t len, uint16_t port)
{
    for (int i = 0; i < MAX_FDS; i++) {
        sock *t = n->fds[i];
        if (!t || t->type != SOCK_DGRAM || !t->bound || t->local.port != port || t->ndgrams >= DGRAM_QUEUE)
            continue;
        bool seen = false;
        for (int j = 0; j < i && !seen; j++)
            seen = n->fds[j] == t;
        if (seen)
            continue;
        uint8_t *copy = malloc(len ? len : 1);
        if (!copy)
            return;
        memcpy(copy, data, len);
        t->dgrams[t->ndgrams++] = (msg){ { r->iface.ip, from->local.port }, len, copy };
    }
}

static int32_t dgram_send(bsd_net *n, sock *s, const void *data, size_t len, bsd_addr dest, int32_t *err)
{
    if (len > DGRAM_MAX)
        return fail(err, BSD_EMSGSIZE);
    route r = route_now();
    if (is_node(&r, dest.ip) || is_broadcast(&r, dest.ip)) {
        autobind(n, s);
        host_sync(n, s, &r);
        if (!s->host)
            return fail(err, BSD_ENETUNREACH);
        uint32_t to = dest.ip == 0xffffffffu ? (r.iface.ip | ~r.iface.mask) : dest.ip;
        if (n->udp.send(s->host, data, len, to, dest.port) == RL_NET_FAILED)
            return fail(err, BSD_ENETUNREACH);
        count(s, true, len, (bsd_addr){ to, dest.port });
        traffic_report(n);
        if (is_broadcast(&r, dest.ip))
            loop_broadcast(n, s, &r, data, len, dest.port);
        return (int32_t)len;
    }
    if (!is_self(dest.ip))
        return fail(err, BSD_ENETUNREACH);
    autobind(n, s);
    sock *t = find_dgram(n, dest.port);
    if (t && t->ndgrams < DGRAM_QUEUE) {
        uint8_t *copy = malloc(len ? len : 1);
        if (!copy)
            return fail(err, BSD_EMFILE);
        memcpy(copy, data, len);
        t->dgrams[t->ndgrams].from = s->local;
        t->dgrams[t->ndgrams].len = len;
        t->dgrams[t->ndgrams].data = copy;
        t->ndgrams++;
    }
    return (int32_t)len;
}

/** @brief Sends on a stream socket connected through a host socket, blocking as the descriptor's mode says. Lock held. */
static int32_t host_send(bsd_net *n, int32_t fd, const void *data, size_t len, int32_t *err)
{
    size_t sent = 0;
    for (;;) {
        sock *s = get(n, fd);
        if (!s) {
            *err = BSD_EBADF;
            return -1;
        }
        pump(n, s);
        if (!s->connecting) {
            if (s->shut_wr || s->peer_gone || !s->host) {
                if (!sent)
                    *err = BSD_EPIPE;
                return sent ? (int32_t)sent : -1;
            }
            long w = rl_net_send(s->host, (const uint8_t *)data + sent, len - sent);
            if (w > 0) {
                sent += (size_t)w;
                count(s, true, (size_t)w, s->remote);
            }
            if (sent == len)
                return (int32_t)sent;
            if (w == RL_NET_FAILED) {
                host_lost(s, 0);
                if (!sent)
                    *err = BSD_EPIPE;
                return sent ? (int32_t)sent : -1;
            }
        }
        if (!wait_step(n, s->nonblock)) {
            if (!sent)
                *err = BSD_EWOULDBLOCK;
            return sent ? (int32_t)sent : -1;
        }
    }
}

int32_t bsd_net_send(bsd_net *n, int32_t fd, const void *data, size_t len, const uint8_t *sockaddr, size_t alen,
                     int32_t *err)
{
    *err = 0;
    pthread_mutex_lock(&n->lock);
    sock *s = get(n, fd);
    int32_t r = -1;
    bsd_addr dest;
    if (!s || s->type == TYPE_EVENTFD) {
        *err = s ? BSD_ENOTSOCK : BSD_EBADF;
    } else if (s->type == SOCK_RAW) {
        *err = BSD_ENETUNREACH;
    } else if (s->type == SOCK_DGRAM) {
        if (sockaddr) {
            if (addr_parse(sockaddr, alen, &dest, err))
                r = dgram_send(n, s, data, len, dest, err);
        } else if (s->connected) {
            r = dgram_send(n, s, data, len, s->remote, err);
        } else {
            *err = BSD_EDESTADDRREQ;
        }
    } else if (!s->connected) {
        *err = BSD_ENOTCONN;
    } else if (s->host || s->connecting) {
        r = host_send(n, fd, data, len, err);
    } else {
        size_t sent = 0;
        for (;;) {
            s = get(n, fd);
            if (!s) {
                r = -1;
                *err = BSD_EBADF;
                break;
            }
            if (s->shut_wr || s->peer_gone || !s->peer) {
                r = sent ? (int32_t)sent : -1;
                if (!sent)
                    *err = BSD_EPIPE;
                break;
            }
            sock *p = s->peer;
            size_t room = STREAM_CAP - p->len;
            size_t take = len - sent < room ? len - sent : room;
            if (take) {
                uint8_t *nb = realloc(p->buf, p->len + take);
                if (!nb) {
                    *err = BSD_EMFILE;
                    break;
                }
                p->buf = nb;
                memcpy(p->buf + p->len, (const uint8_t *)data + sent, take);
                p->len += take;
                sent += take;
            }
            if (sent == len) {
                r = (int32_t)sent;
                break;
            }
            if (!wait_step(n, s->nonblock)) {
                r = sent ? (int32_t)sent : -1;
                if (!sent)
                    *err = BSD_EWOULDBLOCK;
                break;
            }
        }
    }
    pthread_mutex_unlock(&n->lock);
    return r;
}

int32_t bsd_net_recv(bsd_net *n, int32_t fd, void *data, size_t cap, uint32_t flags, uint8_t from[16], int32_t *err)
{
    *err = 0;
    pthread_mutex_lock(&n->lock);
    int32_t r = -1;
    for (;;) {
        sock *s = get(n, fd);
        if (!s) {
            *err = BSD_EBADF;
            break;
        }
        bool nonblock = s->nonblock || (flags & BSD_MSG_DONTWAIT);
        pump(n, s);
        if (s->type == TYPE_EVENTFD) {
            if (cap < 8) {
                *err = BSD_EINVAL;
                break;
            }
            if (s->counter) {
                uint64_t v = s->semaphore ? 1 : s->counter;
                s->counter -= v;
                memcpy(data, &v, 8);
                r = 8;
                break;
            }
        } else if (s->type == SOCK_DGRAM) {
            if (s->ndgrams) {
                msg m = s->dgrams[0];
                size_t take = m.len < cap ? m.len : cap;
                memcpy(data, m.data, take);
                if (from)
                    bsd_addr_pack(from, m.from);
                if (!(flags & BSD_MSG_PEEK)) {
                    memmove(s->dgrams, s->dgrams + 1, (size_t)(s->ndgrams - 1) * sizeof s->dgrams[0]);
                    s->ndgrams--;
                    free(m.data);
                }
                r = (int32_t)take;
                break;
            }
        } else if (s->type == SOCK_STREAM) {
            if (!s->connected) {
                *err = BSD_ENOTCONN;
                break;
            }
            if (s->len) {
                size_t take = s->len < cap ? s->len : cap;
                memcpy(data, s->buf, take);
                if (from)
                    bsd_addr_pack(from, s->remote);
                if (!(flags & BSD_MSG_PEEK)) {
                    memmove(s->buf, s->buf + take, s->len - take);
                    s->len -= take;
                }
                r = (int32_t)take;
                break;
            }
            if (s->eof_in) {
                r = 0;
                break;
            }
        } else {
            *err = BSD_ENOTCONN;
            break;
        }
        if (nonblock) {
            *err = BSD_EWOULDBLOCK;
            break;
        }
        wait_step(n, false);
    }
    pthread_mutex_unlock(&n->lock);
    return r;
}

int32_t bsd_net_name(bsd_net *n, int32_t fd, bool peer, uint8_t out[16], int32_t *err)
{
    *err = 0;
    pthread_mutex_lock(&n->lock);
    sock *s = get(n, fd);
    int32_t r = 0;
    if (!s || s->type == TYPE_EVENTFD) {
        r = fail(err, s ? BSD_ENOTSOCK : BSD_EBADF);
    } else if (peer) {
        if (!s->connected)
            r = fail(err, BSD_ENOTCONN);
        else
            bsd_addr_pack(out, s->remote);
    } else {
        bsd_addr_pack(out, s->bound ? s->local : (bsd_addr){ 0, 0 });
    }
    pthread_mutex_unlock(&n->lock);
    return r;
}

int32_t bsd_net_getsockopt(bsd_net *n, int32_t fd, uint32_t level, uint32_t name, void *out, size_t cap, uint32_t *len,
                           int32_t *err)
{
    *err = 0;
    pthread_mutex_lock(&n->lock);
    sock *s = get(n, fd);
    int32_t r = 0;
    if (!s) {
        r = fail(err, BSD_EBADF);
    } else {
        int32_t v = 0;
        int i = lookup_opt(s, level, name);
        if (i >= 0)
            v = s->opts[i].value;
        else if (level == SOL_SOCKET && name == SO_TYPE)
            v = s->type == TYPE_EVENTFD ? 0 : s->type;
        else if (level == SOL_SOCKET && (name == SO_SNDBUF || name == SO_RCVBUF))
            v = 65536;
        else if (level == SOL_SOCKET && name == SO_ERROR) {
            v = s->so_error;
            s->so_error = 0;
        }
        size_t take = cap < 4 ? cap : 4;
        memcpy(out, &v, take);
        *len = (uint32_t)take;
    }
    pthread_mutex_unlock(&n->lock);
    return r;
}

int32_t bsd_net_setsockopt(bsd_net *n, int32_t fd, uint32_t level, uint32_t name, const void *val, size_t len,
                           int32_t *err)
{
    *err = 0;
    pthread_mutex_lock(&n->lock);
    sock *s = get(n, fd);
    int32_t r = 0;
    if (!s) {
        r = fail(err, BSD_EBADF);
    } else {
        int32_t v = 0;
        memcpy(&v, val, len < 4 ? len : 4);
        int i = lookup_opt(s, level, name);
        if (i < 0)
            for (i = 0; i < MAX_OPTS && s->opts[i].set; i++) {
            }
        if (i < MAX_OPTS) {
            s->opts[i].set = true;
            s->opts[i].level = level;
            s->opts[i].name = name;
            s->opts[i].value = v;
        }
    }
    pthread_mutex_unlock(&n->lock);
    return r;
}

int32_t bsd_net_fcntl(bsd_net *n, int32_t fd, int32_t cmd, int32_t arg, int32_t *err)
{
    *err = 0;
    pthread_mutex_lock(&n->lock);
    sock *s = get(n, fd);
    int32_t r = 0;
    if (!s) {
        r = fail(err, BSD_EBADF);
    } else if (cmd == F_GETFL) {
        r = O_RDWR | (s->nonblock ? FD_NONBLOCK : 0);
    } else if (cmd == F_SETFL) {
        s->nonblock = (arg & FD_NONBLOCK) != 0;
    } else if (cmd != F_GETFD && cmd != F_SETFD) {
        r = fail(err, BSD_EINVAL);
    }
    pthread_mutex_unlock(&n->lock);
    return r;
}

int32_t bsd_net_shutdown(bsd_net *n, int32_t fd, int32_t how, int32_t *err)
{
    *err = 0;
    pthread_mutex_lock(&n->lock);
    sock *s = get(n, fd);
    int32_t r = 0;
    if (!s || s->type == TYPE_EVENTFD) {
        r = fail(err, s ? BSD_ENOTSOCK : BSD_EBADF);
    } else if (how < 0 || how > 2) {
        r = fail(err, BSD_EINVAL);
    } else if (s->type == SOCK_STREAM && !s->connected) {
        r = fail(err, BSD_ENOTCONN);
    } else {
        if (how == 0 || how == 2)
            s->eof_in = true;
        if ((how == 1 || how == 2) && s->type == SOCK_STREAM) {
            s->shut_wr = true;
            if (s->peer)
                s->peer->eof_in = true;
        }
    }
    pthread_mutex_unlock(&n->lock);
    return r;
}

int32_t bsd_net_pending(bsd_net *n, int32_t fd, int32_t *err)
{
    *err = 0;
    pthread_mutex_lock(&n->lock);
    sock *s = get(n, fd);
    int32_t r = 0;
    if (s)
        pump(n, s);
    if (!s) {
        r = fail(err, BSD_EBADF);
    } else if (s->type == SOCK_DGRAM) {
        r = s->ndgrams ? (int32_t)s->dgrams[0].len : 0;
    } else if (s->type == SOCK_STREAM) {
        r = (int32_t)s->len;
    }
    pthread_mutex_unlock(&n->lock);
    return r;
}

int32_t bsd_net_set_nonblock(bsd_net *n, int32_t fd, bool on, int32_t *err)
{
    *err = 0;
    pthread_mutex_lock(&n->lock);
    sock *s = get(n, fd);
    int32_t r = 0;
    if (!s)
        r = fail(err, BSD_EBADF);
    else
        s->nonblock = on;
    pthread_mutex_unlock(&n->lock);
    return r;
}

uint16_t bsd_net_revents(bsd_net *n, int32_t fd, uint16_t events)
{
    pthread_mutex_lock(&n->lock);
    sock *s = get(n, fd);
    uint16_t rev = 0;
    if (s)
        pump(n, s);
    if (!s) {
        rev = BSD_POLLNVAL;
    } else if (s->type == TYPE_EVENTFD) {
        if (s->counter)
            rev |= BSD_POLLIN;
        rev |= BSD_POLLOUT;
    } else if (s->type == SOCK_DGRAM) {
        if (s->ndgrams)
            rev |= BSD_POLLIN;
        rev |= BSD_POLLOUT;
    } else if (s->type == SOCK_STREAM) {
        if (s->listening) {
            if (s->queued)
                rev |= BSD_POLLIN;
        } else if (s->connected) {
            if (s->len || s->eof_in)
                rev |= BSD_POLLIN;
            if (s->peer_gone)
                rev |= BSD_POLLHUP;
            else if (s->host ? !s->connecting && !s->shut_wr : s->peer && s->peer->len < STREAM_CAP && !s->shut_wr)
                rev |= BSD_POLLOUT;
        }
    }
    pthread_mutex_unlock(&n->lock);
    return rev & (uint16_t)(events | BSD_POLLERR | BSD_POLLHUP | BSD_POLLNVAL);
}

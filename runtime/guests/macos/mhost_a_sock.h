/**
 * @file mhost_a_sock.h
 * @brief The host's sockets and readiness for the macOS layer's socket, select and poll calls (sys_a_sock.c,
 * sys_a_wait.c), in mhost.h's style: Darwin values in and out (address families, socket types, MSG_* flags), the
 * negative Darwin errno on failure, and a socket's host handle as an int. mhost_a_sock_posix.c serves POSIX hosts
 * (Linux, Android, macOS, iOS), mhost_a_sock_win.c Windows (Winsock 2).
 */
#ifndef RL_MACOS_MHOST_A_SOCK_H
#define RL_MACOS_MHOST_A_SOCK_H
#include "mhost_a.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief A socket address in host-neutral form: Darwin's family (1 unix, 2 inet, 30 inet6, 0 unspecified). */
typedef struct mhs_addr {
    int family;
    uint8_t port[2];
    uint8_t addr[16];
    uint32_t flow;
    uint32_t scope;
    char path[1024];
} mhs_addr;

/** @brief What a descriptor is ready for, as mhs_ready reports it. */
enum {
    MHS_R = 1,
    MHS_REOF = 2,
    MHS_W = 4,
    MHS_WEOF = 8,
    MHS_PRI = 16,
    MHS_ERR = 32,
};

/** @brief The kinds of descriptor mhs_ready and mhs_wait look at. */
enum {
    MHS_KIND_SOCKET,
    MHS_KIND_PIPE,
    MHS_KIND_OTHER,
};

/** @brief The socket options the layer hands to the host, with Darwin's meaning. */
enum {
    MHS_OPT_REUSEADDR,
    MHS_OPT_KEEPALIVE,
    MHS_OPT_DONTROUTE,
    MHS_OPT_BROADCAST,
    MHS_OPT_OOBINLINE,
    MHS_OPT_REUSEPORT,
    MHS_OPT_SNDBUF,
    MHS_OPT_RCVBUF,
    MHS_OPT_RCVLOWAT,
    MHS_OPT_ERROR,
    MHS_OPT_NREAD,
    MHS_OPT_NWRITE,
    MHS_OPT_TCP_NODELAY,
    MHS_OPT_TCP_MAXSEG,
    MHS_OPT_TCP_KEEPIDLE,
    MHS_OPT_TCP_KEEPINTVL,
    MHS_OPT_TCP_KEEPCNT,
    MHS_OPT_TCP_NOTSENT_LOWAT,
    MHS_OPT_IP_TOS,
    MHS_OPT_IP_TTL,
    MHS_OPT_IP_MULTICAST_TTL,
    MHS_OPT_IP_MULTICAST_LOOP,
    MHS_OPT_V6ONLY,
    MHS_OPT_IPV6_UNICAST_HOPS,
    MHS_OPT_IPV6_MULTICAST_HOPS,
    MHS_OPT_IPV6_MULTICAST_LOOP,
    MHS_OPT_IPV6_TCLASS,
};

/** @brief socket(2) with a Darwin domain, type and protocol: the host handle (close-on-exec, never SIGPIPE). */
int64_t mhs_socket(int domain, int type, int proto);
/** @brief socketpair(2) of AF_UNIX sockets of a Darwin type: the two host handles in h. */
int64_t mhs_socketpair(int type, int h[2]);
/** @brief bind(2). */
int64_t mhs_bind(int h, const mhs_addr *a);
/** @brief connect(2). */
int64_t mhs_connect(int h, const mhs_addr *a);
/** @brief listen(2). */
int64_t mhs_listen(int h, int backlog);
/** @brief accept(2): the new host handle, the peer's address in *peer. */
int64_t mhs_accept(int h, mhs_addr *peer);
/** @brief getsockname(2), or getpeername(2) when peer is set. */
int64_t mhs_name(int h, bool peer, mhs_addr *out);
/** @brief shutdown(2) with SHUT_RD 0, SHUT_WR 1, SHUT_RDWR 2. */
int64_t mhs_shutdown(int h, int how);
/**
 * @brief sendmsg(2) of n buffers with Darwin MSG_* flags, to *to when given, passing the nfds host descriptors fds as
 * SCM_RIGHTS when nfds is not 0; never raises SIGPIPE. The bytes sent.
 */
int64_t mhs_send(int h, const mh_iov *v, int n, const mhs_addr *to, const int *fds, int nfds, int flags);
/**
 * @brief recvmsg(2) into n buffers with Darwin MSG_* flags: the bytes received, the sender in *from when given (family
 * 0 when there is none), up to *nfds received host descriptors in fds (*nfds set to how many arrived; those that did
 * not fit are closed) and Darwin's result flags (MSG_OOB, MSG_EOR, MSG_TRUNC, MSG_CTRUNC) in *out_flags.
 */
int64_t mhs_recv(int h, mh_iov *v, int n, mhs_addr *from, int *fds, int *nfds, int flags, int *out_flags);
/** @brief Sets an integer option (MHS_OPT_*). */
int64_t mhs_setint(int h, int opt, int value);
/** @brief Reads an integer option (MHS_OPT_*); MHS_OPT_ERROR as a Darwin errno. */
int64_t mhs_getint(int h, int opt, int *value);
/** @brief SO_RCVTIMEO (send false) or SO_SNDTIMEO in microseconds, 0 for none. */
int64_t mhs_settimeo(int h, bool send, int64_t us);
/** @brief SO_LINGER. */
int64_t mhs_setlinger(int h, bool on, int seconds);
/** @brief IP_ADD_MEMBERSHIP or IP_DROP_MEMBERSHIP (v6 false: 8 bytes of struct ip_mreq) or the IPv6 ones (20 bytes). */
int64_t mhs_membership(int h, bool v6, bool join, const uint8_t *req, uint32_t len);
/** @brief The process id and credentials of a connected AF_UNIX socket's peer. */
int64_t mhs_peercred(int h, uint32_t *pid, uint32_t *uid, uint32_t *gid);
/** @brief close(2) of a host socket. */
int64_t mhs_close(int h);
/** @brief dup(2) of a host socket. */
int64_t mhs_dup(int h);
/** @brief read(2) of a host socket (recv without flags). */
int64_t mhs_read(int h, void *buf, size_t n);
/** @brief write(2) of a host socket: send without SIGPIPE. */
int64_t mhs_write(int h, const void *buf, size_t n);
/** @brief Dissolves a datagram socket's association (connect to AF_UNSPEC). */
int64_t mhs_disconnect(int h);
/**
 * @brief Whether host descriptor h (one received through SCM_RIGHTS) is a socket: 1 with its Darwin domain and type
 * and whether it listens or is connected, 0 when it is not a socket (*fifo set for a pipe or FIFO).
 */
int64_t mhs_describe(int h, int *domain, int *type, bool *listening, bool *connected, bool *fifo);
/** @brief A monotonic clock in milliseconds. */
int64_t mhs_now_ms(void);
/** @brief What host descriptor h of a kind (MHS_KIND_*) is ready for now: MHS_* bits in *flags. */
int64_t mhs_ready(int h, int kind, uint32_t *flags);
/**
 * @brief Waits at most ms milliseconds (negative: no limit) until one of the n host descriptors h (those not -1) may
 * have become ready for want[i] (MHS_R, MHS_W, MHS_PRI bits); returns early on any change, so callers look again.
 */
int64_t mhs_wait(const int *h, const int *kind, const uint8_t *want, int n, int64_t ms);
#endif

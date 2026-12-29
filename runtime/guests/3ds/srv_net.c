/** @file srv_net.c
 * @brief Buffer ownership for libctru's socInit and the offline httpcInit path.
 * https://github.com/devkitPro/libctru/tree/b6a148795aa173d5708ddf8352bc6411c1671fad/libctru/source/services
 */
#include "ctrsvc.h"
#include "services.h"

#include <relift/net.h>
#include <errno.h>
#include <stdlib.h>

static bool buffer_request(const ctr_call *k)
{
    if (k->cmd[0] != 0x00010044u || k->cmd[2] != 0x20 || k->cmd[4] != 0 || !k->r.has_pid)
        return false;
    if (!k->cmd[1])
        return !k->cmd[5];
    if (k->r.handle_count != 1 || k->r.handles[0]->kind != CTR_K_MEMBLOCK)
        return false;
    const ctr_memblock *block = (const ctr_memblock *)k->r.handles[0];
    return block->size == k->cmd[1] && block->other_perm == (CTR_PERM_R | CTR_PERM_W);
}

struct soc_endpoint {
    rl_net_sock *host;
    unsigned refs;
};

static struct soc_socket {
    struct soc_endpoint *endpoint;
    uint8_t type, flags;
    bool bound;
} sockets[64];
static ctr_session *socket_owner;

#if !defined(__wasm__)
static void release_endpoint(struct soc_endpoint *endpoint)
{
    if (endpoint && --endpoint->refs == 0) {
        rl_net_close(endpoint->host);
        free(endpoint);
    }
}

static bool install_endpoint(struct soc_socket *slot, rl_net_sock *host, uint8_t type, bool bound)
{
    struct soc_endpoint *endpoint = malloc(sizeof *endpoint);
    if (!endpoint) {
        rl_net_close(host);
        return false;
    }
    *endpoint = (struct soc_endpoint){ .host = host, .refs = 1 };
    *slot = (struct soc_socket){ .endpoint = endpoint, .type = type, .bound = bound };
    return true;
}
#endif

static void close_socket(struct soc_socket *slot)
{
#if !defined(__wasm__)
    release_endpoint(slot->endpoint);
#endif
    *slot = (struct soc_socket){0};
}

static void release_buffer(ctr_obj *obj)
{
    ctr_session *session = (ctr_session *)obj;
    if (socket_owner == session) {
        socket_owner = NULL;
        for (size_t i = 0; i < sizeof sockets / sizeof sockets[0]; i++)
            close_socket(&sockets[i]);
    }
    if (session->state)
        ctr_obj_unref(session->state);
    session->state = NULL;
}

/** @brief https://3dbrew.org/wiki/SOCU:InitializeSockets and libctru soc/soc_init.c. */
static int initialize_sockets(ctr_call *k)
{
    if (!buffer_request(k) || !k->cmd[1])
        return ctr_unsupported(k, "InitializeSockets requires one new shared socket buffer");
    if (socket_owner)
        return ctr_reply(k, 0xC8A0700Bu, 1);
    socket_owner = k->s;
    ctr_obj_ref(k->r.handles[0]);
    k->s->state = k->r.handles[0];
    k->s->o.drop = release_buffer;
    return ctr_reply(k, CTR_OK, 1);
}

/** @brief https://3dbrew.org/wiki/SOCU:ShutdownSockets; socExit closes its own buffer handle first. */
static int shutdown_sockets(ctr_call *k)
{
    if (k->cmd[0] != 0x00190000u || !k->s->state)
        return ctr_unsupported(k, "ShutdownSockets without an initialized session");
    release_buffer(&k->s->o);
    return ctr_reply(k, CTR_OK, 1);
}

/** @brief https://3dbrew.org/wiki/HTTPC:Initialize and https://3dbrew.org/wiki/HTTP_Services#Error_codes.
 * libctru httpc.c also allows no POST buffer. Relift has no network connection. */
static int initialize_http(ctr_call *k)
{
    if (!buffer_request(k))
        return ctr_unsupported(k, "Initialize with an unsupported POST buffer");
    return ctr_reply(k, 0xD8A0A046u, 1);
}

/** @brief libctru services/soc/soc_common.c _net_error_code_map: EBADF 8, EMFILE 33, ENETDOWN 38.
 * Word one is the IPC result; word two carries the signed socket operation result. */
static int socket_result(ctr_call *k, int value)
{
    k->cmd[2] = (uint32_t)value;
    return ctr_reply(k, CTR_OK, 2);
}

#if !defined(__wasm__)
static int socket_errno(int error)
{
    if (error == EAGAIN || error == EWOULDBLOCK)
        return -6;
    switch (error) {
    case 0: return 0;
    case EACCES: return -2;
    case EADDRINUSE: return -3;
    case EADDRNOTAVAIL: return -4;
    case EAFNOSUPPORT: return -5;
    case EALREADY: return -7;
    case EBADF: return -8;
    case ECONNABORTED: return -13;
    case ECONNREFUSED: return -14;
    case ECONNRESET: return -15;
    case EDESTADDRREQ: return -17;
    case EHOSTUNREACH: return -23;
    case EINPROGRESS: return -26;
    case EINTR: return -27;
    case EINVAL: return -28;
    case EIO: return -29;
    case EISCONN: return -30;
    case EMFILE: return -33;
    case EMSGSIZE: return -35;
    case ENETDOWN: return -38;
    case ENETRESET: return -39;
    case ENETUNREACH: return -40;
    case ENFILE: return -41;
    case ENOBUFS: return -42;
    case ENOMEM: return -49;
    case ENOTCONN: return -56;
    case ENOTSOCK: return -59;
    case EOPNOTSUPP: return -63;
    case EPIPE: return -66;
    case ETIMEDOUT: return -76;
    default: return 1;
    }
}

static int socket_host_result(ctr_call *k, int error)
{
    int result = socket_errno(error);
    return result > 0 ? ctr_unsupported(k, "unmapped host socket error") : socket_result(k, result);
}
#endif

static unsigned socket_slot(void)
{
    unsigned slot = 0;
    while (slot < sizeof sockets / sizeof sockets[0] && sockets[slot].type)
        slot++;
    return slot;
}

static struct soc_socket *socket_at(uint32_t fd)
{
    uint32_t slot = fd - 1;
    return slot < sizeof sockets / sizeof sockets[0] && sockets[slot].type ? &sockets[slot] : NULL;
}

static bool socket_transfer(const ctr_call *k, uint32_t header)
{
    return k->cmd[0] == header && k->r.has_pid;
}

static bool loopback(uint32_t ip) { return ip >> 24 == 127; }

static bool read_socket_address(const ctr_call *k, uint32_t index, uint32_t length, uint32_t *ip, uint16_t *port)
{
    uint8_t addr[8];
    uint32_t address, size;
    if (length < sizeof addr || !ctr_in_static(k, index, &address, &size) || size != sizeof addr ||
        !ctr_mem_ok(address, sizeof addr, false) || !ctr_read(address, addr, sizeof addr) ||
        addr[0] != sizeof addr || addr[1] != 2)
        return false;
    *ip = (uint32_t)addr[4] << 24 | (uint32_t)addr[5] << 16 | (uint32_t)addr[6] << 8 | addr[7];
    *port = (uint16_t)((uint16_t)addr[2] << 8 | addr[3]);
    return true;
}

#if !defined(__wasm__)
static bool socket_output(const ctr_call *k, uint32_t index, uint32_t size)
{
    uint32_t desc = ctr_read32(k->t->tls + 0x180u + 8u * index);
    uint32_t addr = ctr_read32(k->t->tls + 0x184u + 8u * index);
    uint32_t tag = desc & 0x3FFFu;
    return (tag == 2u || tag == (index << 10 | 2u)) && desc >> 14 >= size && ctr_mem_ok(addr, size, true);
}

static bool write_socket_address(ctr_call *k, uint32_t index, uint32_t ip, uint16_t port)
{
    uint8_t buf[28] = { 8, 2, (uint8_t)(port >> 8), (uint8_t)port, (uint8_t)(ip >> 24),
                        (uint8_t)(ip >> 16), (uint8_t)(ip >> 8), (uint8_t)ip };
    return ctr_reply_static_out(k, index, buf, sizeof buf);
}

static bool reply_socket_address(ctr_call *k, int result, uint32_t ip, uint16_t port)
{
    socket_result(k, result);
    return write_socket_address(k, 0, ip, port);
}

struct socket_wait {
    rl_net_sock *host;
    uint8_t events;
    int ready;
};

static void poll_socket(void *arg)
{
    struct socket_wait *wait = arg;
    uint8_t revents = 0;
    wait->ready = rl_net_poll(&wait->host, &wait->events, &revents, 1, 10);
}

static bool has_session_handle(const ctr_session *session)
{
    for (uint32_t i = 1; i < ctr_p.handle_cap; i++)
        if (ctr_p.handles[i] == &session->o)
            return true;
    return false;
}

static int wait_socket(ctr_call *k, struct soc_socket *slot, uint8_t events, bool *ready)
{
    struct soc_endpoint *endpoint = slot->endpoint;
    endpoint->refs++;
    struct socket_wait wait = { .host = endpoint->host, .events = events };
    bool running = ctr_external_wait(k->t, poll_socket, &wait);
    bool open = k->s == socket_owner && slot->endpoint == endpoint && has_session_handle(k->s);
    release_endpoint(endpoint);
    if (!running)
        return 1;
    if (!open)
        return ctr_unsupported(k, "socket closed while waiting for readiness");
    if (wait.ready < 0)
        return ctr_unsupported(k, "native socket readiness wait failed");
    if (ready)
        *ready = wait.ready > 0;
    return 0;
}

static int bind_loopback_datagram(struct soc_socket *slot)
{
    if (slot->bound)
        return 0;
    int error = 0;
    if (!rl_net_bind(slot->endpoint->host, 0x7F000001u, 0, &error))
        return error;
    slot->bound = true;
    return 0;
}
#endif

static int socket_open(ctr_call *k)
{
    if (k->s != socket_owner || !socket_transfer(k, 0x000200C2u) || k->cmd[1] != 2 ||
        (k->cmd[2] != 1 && k->cmd[2] != 2) || k->cmd[3])
        return ctr_unsupported(k, "expected initialized IPv4 stream or datagram socket, protocol zero");
    unsigned slot = socket_slot();
    if (slot == sizeof sockets / sizeof sockets[0])
        return socket_result(k, -33);
    uint8_t type = (uint8_t)k->cmd[2];
#if defined(__wasm__)
    sockets[slot] = (struct soc_socket){ .type = type };
#else
    int error = 0;
    rl_net_sock *host = rl_net_open_nonblocking(type == 2, &error);
    if (!host)
        return socket_host_result(k, error);
    if (!install_endpoint(&sockets[slot], host, type, false))
        return socket_host_result(k, ENOMEM);
#endif
    return socket_result(k, (int)slot + 1);
}

static int socket_operation(ctr_call *k)
{
    if (k->s != socket_owner || (!socket_transfer(k, 0x000B0042u) && !socket_transfer(k, 0x00060084u)))
        return ctr_unsupported(k, "expected initialized socket request with process ID");
    struct soc_socket *slot = socket_at(k->cmd[1]);
    if (!slot)
        return socket_result(k, -8);
    if (k->r.id == 0xB) {
        close_socket(slot);
        return socket_result(k, 0);
    }
    uint32_t ip;
    uint16_t port;
    if (k->r.static_count != 1 || !read_socket_address(k, 0, k->cmd[2], &ip, &port) || !(ip >> 24))
        return ctr_unsupported(k, "expected IPv4 destination");
#if defined(__wasm__)
    if (loopback(ip))
        return ctr_unsupported(k, "native socket backend unavailable");
    if (slot->type != 1)
        return ctr_unsupported(k, "expected external IPv4 stream destination");
    return socket_result(k, -38);
#else
    if (!loopback(ip))
        return socket_result(k, -38);
    int error = slot->type == 2 ? bind_loopback_datagram(slot) : 0;
    if (!error)
        error = rl_net_connect(slot->endpoint->host, ip, port);
    if (slot->type == 1 && !(slot->flags & 4u) && (error == EINPROGRESS || error == EALREADY)) {
        bool ready = false;
        while (!ready) {
            int status = wait_socket(k, slot, RL_NET_OUT, &ready);
            if (status)
                return status;
        }
        error = rl_net_pending_error(slot->endpoint->host);
    }
    return socket_host_result(k, error);
#endif
}

static int socket_endpoint(ctr_call *k)
{
#if defined(__wasm__)
    return ctr_unsupported(k, "native socket backend unavailable");
#else
    uint32_t header = ctr_ipc_header(k->r.id, 2, k->r.id == 5 ? 4 : 2);
    if (!socket_transfer(k, header))
        return ctr_unsupported(k, "expected IPv4 socket endpoint request with process ID");
    if (k->s != socket_owner)
        return ctr_reply(k, 0xD8E07006u, 1);
    struct soc_socket *slot = socket_at(k->cmd[1]);
    if (!slot)
        return ctr_reply(k, 0xD8E07007u, 1);
    switch (k->r.id) {
    case 3:
        if (!slot->bound)
            return ctr_unsupported(k, "listen requires an explicit loopback bind");
        return socket_host_result(k, rl_net_listen(slot->endpoint->host, (int32_t)k->cmd[2]));
    case 5: {
        uint32_t ip;
        uint16_t port;
        if (k->r.static_count != 1 || k->cmd[2] != 8 || !read_socket_address(k, 0, 8, &ip, &port) || !loopback(ip))
            return ctr_unsupported(k, "bind requires an explicit IPv4 loopback address");
        int error = 0;
        if (!rl_net_bind(slot->endpoint->host, ip, port, &error))
            return socket_host_result(k, error);
        slot->bound = true;
        return socket_result(k, 0);
    }
    default:
        break;
    }
    if (k->cmd[2] != 28 || !socket_output(k, 0, 28))
        return ctr_unsupported(k, "expected writable IPv4 address output of 28 bytes");
    uint32_t ip;
    uint16_t port;
    if (k->r.id == 4) {
        if (!slot->bound || slot->type != 1)
            return ctr_unsupported(k, "accept requires a bound IPv4 stream socket");
        bool blocking = !(slot->flags & 4u);
        unsigned free_slot;
        rl_net_sock *host;
        for (;;) {
            free_slot = socket_slot();
            if (free_slot == sizeof sockets / sizeof sockets[0])
                return socket_result(k, -33);
            int error = 0;
            host = rl_net_accept(slot->endpoint->host, &ip, &port, &error);
            if (host)
                break;
            if (!blocking || (error != EAGAIN && error != EWOULDBLOCK))
                return socket_host_result(k, error);
            int status = wait_socket(k, slot, RL_NET_IN, NULL);
            if (status)
                return status;
            if (!socket_output(k, 0, 28))
                return ctr_unsupported(k, "accept output changed while waiting");
        }
        if (!loopback(ip)) {
            rl_net_close(host);
            return ctr_unsupported(k, "accept requires a loopback peer");
        }
        if (!install_endpoint(&sockets[free_slot], host, 1, true))
            return socket_host_result(k, ENOMEM);
        if (!reply_socket_address(k, (int)free_slot + 1, ip, port)) {
            close_socket(&sockets[free_slot]);
            return ctr_unsupported(k, "IPv4 address output is not writable");
        }
        return 0;
    }
    int error = rl_net_name(slot->endpoint->host, k->r.id == 0x18, &ip, &port);
    if (error)
        return socket_host_result(k, error);
    if (!reply_socket_address(k, 0, ip, port))
        return ctr_unsupported(k, "IPv4 address output is not writable");
    return 0;
#endif
}

#if !defined(__wasm__)
static bool datagram_payload(const ctr_call *k, bool receive, bool mapped, uint32_t len, uint32_t *address)
{
    uint32_t size;
    if (mapped)
        return k->r.mapped_count == 1 && k->r.mapped[0].perm == (receive ? CTR_PERM_W : CTR_PERM_R) &&
               ctr_in_mapped(k, 0, address, &size) && size == len;
    if (k->r.mapped_count)
        return false;
    if (receive)
        return socket_output(k, 0, len);
    return ctr_in_static(k, 2, address, &size) && size == len && ctr_mem_ok(*address, len, false);
}

static int datagram_send(ctr_call *k, struct soc_socket *slot, bool mapped, uint32_t len, uint32_t address)
{
    uint32_t ip;
    uint16_t port;
    if (k->r.static_count != (mapped ? 1u : 2u) || k->cmd[4] != 8 ||
        !read_socket_address(k, 1, 8, &ip, &port) || !loopback(ip))
        return ctr_unsupported(k, "sendto requires an explicit IPv4 loopback destination");
    uint8_t *buf = malloc(len);
    if (!buf)
        return socket_host_result(k, ENOMEM);
    if (!ctr_read(address, buf, len)) {
        free(buf);
        return ctr_unsupported(k, "sendto payload is not readable");
    }
    int error = bind_loopback_datagram(slot);
    long count = error ? -1 : rl_net_sendto_error(slot->endpoint->host, buf, len, ip, port, &error);
    free(buf);
    if (count < 0)
        return socket_host_result(k, error);
    socket_result(k, (int)count);
    if (mapped)
        ctr_reply_mapped(k, 0);
    return 0;
}

static int datagram_receive(ctr_call *k, struct soc_socket *slot, bool mapped, uint32_t len, uint32_t address)
{
    unsigned addr_index = mapped ? 0u : 1u;
    if (!slot->bound || k->r.static_count || k->cmd[4] != 28 || !socket_output(k, addr_index, 28))
        return ctr_unsupported(k, "recvfrom requires a loopback bind and writable IPv4 address output");
    uint8_t *buf = malloc(len);
    if (!buf)
        return socket_host_result(k, ENOMEM);
    uint32_t ip = 0;
    uint16_t port = 0;
    int error = 0;
    bool blocking = !(slot->flags & 4u);
    long count = rl_net_recvfrom_error(slot->endpoint->host, buf, len, &ip, &port, &error);
    while (count == RL_NET_AGAIN && blocking) {
        int status = wait_socket(k, slot, RL_NET_IN, NULL);
        if (status) {
            free(buf);
            return status;
        }
        if (!socket_output(k, addr_index, 28) ||
            (mapped ? !ctr_mem_ok(address, len, true) : !socket_output(k, 0, len))) {
            free(buf);
            return ctr_unsupported(k, "recvfrom output changed while waiting");
        }
        count = rl_net_recvfrom_error(slot->endpoint->host, buf, len, &ip, &port, &error);
    }
    if (count < 0) {
        free(buf);
        int result = socket_errno(error);
        if (result >= 0)
            return ctr_unsupported(k, "unmapped host socket error");
        k->cmd[2] = (uint32_t)result;
        k->cmd[3] = 0;
        return ctr_reply(k, CTR_OK, mapped ? 2 : 3);
    }
    if (!loopback(ip)) {
        free(buf);
        return ctr_unsupported(k, "recvfrom requires a loopback peer");
    }
    uint32_t n = (uint32_t)count;
    k->cmd[2] = n;
    k->cmd[3] = n;
    ctr_reply(k, CTR_OK, mapped ? 2 : 3);
    bool copied = mapped ? (!n || ctr_write(address, buf, n)) : ctr_reply_static_out(k, 0, buf, n);
    free(buf);
    if (!copied || !write_socket_address(k, addr_index, ip, port))
        return ctr_unsupported(k, "recvfrom output is not writable");
    if (mapped)
        ctr_reply_mapped(k, 0);
    return 0;
}
static int socket_transfer_reply(ctr_call *k, bool receive, bool mapped, int value)
{
    k->cmd[2] = (uint32_t)value;
    if (receive && !mapped)
        k->cmd[3] = value < 0 ? 0u : (uint32_t)value;
    return ctr_reply(k, CTR_OK, receive && !mapped ? 3 : 2);
}

static int stream_transfer(ctr_call *k, struct soc_socket *slot, bool receive, bool mapped, uint32_t len,
                           uint32_t address)
{
    uint32_t name_len = k->cmd[4], flags = k->cmd[3];
    rl_net_sock *host = slot->endpoint->host;
    unsigned name_slot = mapped ? 0u : 1u;
    uint32_t ip = 0, supplied = 0, size = 0;
    uint16_t port = 0;
    if (receive) {
        if (k->r.static_count || (name_len && (name_len != 28 || !socket_output(k, name_slot, 28))))
            return ctr_unsupported(k, "expected an optional writable stream peer address");
        if (name_len) {
            int error = rl_net_name(host, true, &ip, &port);
            if (error)
                return socket_host_result(k, error);
            if (!loopback(ip))
                return ctr_unsupported(k, "stream receive requires a loopback peer");
        }
    } else if (name_len || k->r.static_count != (mapped ? 1u : 2u) ||
               !ctr_in_static(k, 1, &supplied, &size) || size != 0) {
        return ctr_unsupported(k, "connected stream send requires no destination");
    }
    uint8_t *buf = malloc(len);
    if (!buf)
        return socket_host_result(k, ENOMEM);
    if (!receive && !ctr_read(address, buf, len)) {
        free(buf);
        return ctr_unsupported(k, "stream payload is not readable");
    }
    int error = 0;
    bool urgent = (flags & 1u) != 0, peek = (flags & 2u) != 0;
    bool blocking = !(slot->flags & 4u) && !(flags & 4u);
    long count;
    for (;;) {
        count = receive ? rl_net_recv_error(host, buf, len, urgent, peek, &error)
                        : rl_net_send_error(host, buf, len, urgent, &error);
        if (count != RL_NET_AGAIN || !blocking)
            break;
        if (urgent) {
            free(buf);
            return ctr_unsupported(k, "blocking urgent stream readiness");
        }
        int status = wait_socket(k, slot, receive ? RL_NET_IN : RL_NET_OUT, NULL);
        if (status) {
            free(buf);
            return status;
        }
        if (receive && ((mapped ? !ctr_mem_ok(address, len, true) : !socket_output(k, 0, len)) ||
                        (name_len && !socket_output(k, name_slot, 28)))) {
            free(buf);
            return ctr_unsupported(k, "stream receive output changed while waiting");
        }
    }
    int value = count >= 0 ? (int)count : socket_errno(error);
    if (count < 0 && value >= 0) {
        free(buf);
        return ctr_unsupported(k, "unmapped host stream error");
    }
    socket_transfer_reply(k, receive, mapped, value);
    if (count >= 0 && receive) {
        uint32_t n = (uint32_t)count;
        bool copied = !n || (mapped ? ctr_write(address, buf, n) : ctr_reply_static_out(k, 0, buf, n));
        if (!copied || (name_len && !write_socket_address(k, name_slot, ip, port))) {
            free(buf);
            return ctr_unsupported(k, "stream transfer output is not writable");
        }
    }
    free(buf);
    if (mapped)
        ctr_reply_mapped(k, 0);
    return 0;
}
#endif

static int socket_datagram(ctr_call *k)
{
#if defined(__wasm__)
    return ctr_unsupported(k, "native socket backend unavailable");
#else
    bool receive = k->r.id <= 8;
    bool mapped = k->r.id == 7 || k->r.id == 9;
    uint32_t header = ctr_ipc_header(k->r.id, 4, receive ? (mapped ? 4 : 2) : 6);
    if (!socket_transfer(k, header))
        return ctr_unsupported(k, "expected an IPv4 datagram request with process ID");
    if (k->s != socket_owner)
        return ctr_reply(k, 0xD8E07006u, 1);
    struct soc_socket *slot = socket_at(k->cmd[1]);
    if (!slot)
        return ctr_reply(k, 0xD8E07007u, 1);
    bool stream = slot->type == 1;
    uint32_t flags = k->cmd[3];
    if (stream ? (flags & ~(receive ? 7u : 5u))
               : ((!receive && !(slot->flags & 4u)) || flags))
        return ctr_unsupported(k, "unsupported socket transfer flags or blocking mode");
    uint32_t address = 0, len = k->cmd[2];
    if (!len || len > (mapped ? 65507u : 0x2000u) || !datagram_payload(k, receive, mapped, len, &address))
        return ctr_unsupported(k, "expected payload matching the socket IPC buffer");
    if (stream)
        return stream_transfer(k, slot, receive, mapped, len, address);
    if (receive)
        return datagram_receive(k, slot, mapped, len, address);
    return datagram_send(k, slot, mapped, len, address);
#endif
}

#if !defined(__wasm__)
struct soc_pollfd {
    uint32_t fd, events, revents;
};

struct soc_poll {
    rl_net_sock *hosts[64];
    uint8_t want[64], got[64];
    int count, ms, ready;
};

static void poll_sockets(void *arg)
{
    struct soc_poll *p = arg;
    p->ready = rl_net_poll(p->hosts, p->want, p->got, p->count, p->ms);
}

static int socket_poll(ctr_call *k)
{
    uint32_t count = k->cmd[1], input, size;
    int32_t ms = (int32_t)k->cmd[2];
    struct soc_pollfd fds[64];
    _Static_assert(sizeof(struct soc_pollfd) == 12, "SOC poll record layout");
    uint32_t bytes = count * (uint32_t)sizeof fds[0];
    if (k->s != socket_owner || !socket_transfer(k, 0x00140084u) || k->r.static_count != 1 ||
        !count || count > sizeof fds / sizeof fds[0] || ms < -1 ||
        !ctr_in_static(k, 10, &input, &size) || size != bytes ||
        !ctr_mem_ok(input, bytes, false) || !ctr_read(input, fds, bytes) || !socket_output(k, 0, bytes))
        return ctr_unsupported(k, "expected a bounded initialized poll request");
    struct soc_poll p = { .count = (int)count };
    struct soc_endpoint *endpoints[64];
    for (uint32_t i = 0; i < count; i++) {
        struct soc_socket *slot = socket_at(fds[i].fd);
        if (!slot || (fds[i].events & ~9u))
            return ctr_unsupported(k, "poll requires existing descriptors and read or write readiness only");
        endpoints[i] = slot->endpoint;
        p.hosts[i] = slot->endpoint->host;
        p.want[i] = (fds[i].events & 1u ? RL_NET_IN : 0) | (fds[i].events & 8u ? RL_NET_OUT : 0);
    }
    uint64_t deadline = ms > 0 ? rl_clock_ns() + (uint64_t)ms * 1000000u : 0;
    for (;;) {
        poll_sockets(&p);
        if (p.ready || ms == 0)
            break;
        uint64_t now = rl_clock_ns();
        if (ms > 0 && now >= deadline)
            break;
        p.ms = ms < 0 || deadline - now >= 10000000u ? 10 : (int)((deadline - now + 999999u) / 1000000u);
        for (uint32_t i = 0; i < count; i++)
            endpoints[i]->refs++;
        bool running = ctr_external_wait(k->t, poll_sockets, &p);
        bool open = k->s == socket_owner && has_session_handle(k->s);
        for (uint32_t i = 0; i < count; i++) {
            struct soc_socket *slot = socket_at(fds[i].fd);
            open = open && slot && slot->endpoint == endpoints[i];
            release_endpoint(endpoints[i]);
        }
        if (!running)
            return 1;
        if (!open || !socket_output(k, 0, bytes))
            return ctr_unsupported(k, "poll descriptors or output changed while waiting");
        if (p.ready)
            break;
        p.ms = 0;
    }
    if (p.ready < 0)
        return ctr_unsupported(k, "native poll failed");
    int ready = 0;
    for (uint32_t i = 0; i < count; i++) {
        if (p.got[i] & RL_NET_ERR)
            return ctr_unsupported(k, "exceptional poll readiness is not established");
        fds[i].revents = (p.got[i] & RL_NET_IN ? 1u : 0u) | (p.got[i] & RL_NET_OUT ? 8u : 0u);
        ready += fds[i].revents != 0;
    }
    socket_result(k, ready);
    return ctr_reply_static_out(k, 0, fds, bytes) ? 0 : ctr_unsupported(k, "poll output is not writable");
}

static int socket_shutdown_write(ctr_call *k)
{
    if (k->s != socket_owner || !socket_transfer(k, 0x000C0082u) || k->cmd[2] != 1)
        return ctr_unsupported(k, "expected an initialized TCP write half-close with process ID");
    struct soc_socket *slot = socket_at(k->cmd[1]);
    uint32_t ip;
    if (!slot || slot->type != 1 || rl_net_name(slot->endpoint->host, true, &ip, NULL) || !loopback(ip))
        return ctr_unsupported(k, "write half-close requires a connected loopback stream");
    return socket_host_result(k, rl_net_shutdown_write(slot->endpoint->host));
}
#else
static int socket_poll(ctr_call *k) { return ctr_unsupported(k, "native socket backend unavailable"); }
static int socket_shutdown_write(ctr_call *k) { return ctr_unsupported(k, "native socket backend unavailable"); }
#endif

/** @brief https://3dbrew.org/wiki/SOCU:fcntl and libctru services/soc/soc_fcntl.c.
 * The guest flag bit is independent of the host's O_NONBLOCK. */
static int socket_flags(ctr_call *k)
{
    if (k->s != socket_owner || k->cmd[0] != 0x001300C2u || !k->r.has_pid)
        return ctr_unsupported(k, "expected initialized fcntl request with process ID");
    struct soc_socket *slot = socket_at(k->cmd[1]);
    if (!slot)
        return socket_result(k, -8);
    if (k->cmd[2] == 3)
        return socket_result(k, slot->flags);
    if (k->cmd[2] != 4 || (k->cmd[3] & ~4u))
        return ctr_unsupported(k, "unknown fcntl operation or socket flags");
    slot->flags = (uint8_t)k->cmd[3];
    return socket_result(k, 0);
}

/// coverage: 3ds/ipc soc:U:0x0001 soc:U:0x0002 soc:U:0x0003 soc:U:0x0004 soc:U:0x0005 soc:U:0x0006 soc:U:0x0007 soc:U:0x0008 soc:U:0x0009 soc:U:0x000A soc:U:0x000B soc:U:0x000C soc:U:0x0013 soc:U:0x0014 soc:U:0x0017 soc:U:0x0018 soc:U:0x0019 http:C:0x0001
static const ctr_cmd soc_cmds[] = {
    { 0x0001, "InitializeSockets", initialize_sockets },
    { 0x0002, "socket", socket_open },
    { 0x0003, "listen", socket_endpoint },
    { 0x0004, "accept", socket_endpoint },
    { 0x0005, "bind", socket_endpoint },
    { 0x0006, "connect", socket_operation },
    { 0x0007, "recvfrom_other", socket_datagram },
    { 0x0008, "recvfrom", socket_datagram },
    { 0x0009, "sendto_other", socket_datagram },
    { 0x000A, "sendto", socket_datagram },
    { 0x000B, "close", socket_operation },
    { 0x000C, "shutdown", socket_shutdown_write },
    { 0x0013, "fcntl", socket_flags },
    { 0x0014, "poll", socket_poll },
    { 0x0017, "getsockname", socket_endpoint },
    { 0x0018, "getpeername", socket_endpoint },
    { 0x0019, "ShutdownSockets", shutdown_sockets },
};

static const ctr_cmd http_cmds[] = {
    { 0x0001, "Initialize", initialize_http },
    { 0x0002, "CreateContext", NULL },
    { 0x0039, "Finalize", NULL },
};

/** @brief https://3dbrew.org/wiki/BOSSU:InitializeSession ignores program ID. The zero-ID form of
 * https://3dbrew.org/wiki/BOSSP:InitializeSessionPrivileged binds the caller too (libctru bossInit).
 */
static int boss_initialize(ctr_call *k)
{
    if (!k->r.has_pid || (k->cmd[0] != 0x00010082u &&
        (k->cmd[0] != 0x04010082u || k->s->service != &ctr_srv_boss_p || k->cmd[1] || k->cmd[2])))
        return ctr_unsupported(k, "only the calling program's BOSS data is available");
    if (k->s->state && k->s->state != &ctr_p)
        return ctr_unsupported(k, "reinitializing a BOSS session with written properties");
    k->s->state = &ctr_p;
    return ctr_reply(k, CTR_OK, 1);
}

typedef struct boss_properties {
    uint8_t data[2][4];
    bool written[2];
} boss_properties;

static void boss_properties_drop(ctr_obj *o)
{
    ctr_session *s = (ctr_session *)o;
    free(s->state);
}

static int boss_property(ctr_call *k)
{
    bool put = k->r.id == 0x0014u;
    if (k->s->service != &ctr_srv_boss_u || !k->s->state ||
        k->cmd[0] != (put ? 0x00140082u : 0x00160082u))
        return ctr_unsupported(k, "expected an initialized BOSS user session");
    uint32_t id = k->cmd[1];
    if (id != 3 && id != 4)
        return ctr_unsupported(k, "unsupported BOSS property ID");
    uint8_t bytes[4];
    if (k->cmd[2] != sizeof bytes || k->r.mapped_count != 1 ||
        k->r.mapped[0].perm != (put ? 1u : 2u) || k->r.mapped[0].size != sizeof bytes)
        return ctr_unsupported(k, "expected one matching four-byte BOSS property buffer");
    uint32_t index = id - 3, addr = k->r.mapped[0].addr;
    boss_properties *props = k->s->state == &ctr_p ? NULL : k->s->state;
    if (put) {
        if (!ctr_read(addr, bytes, sizeof bytes))
            return ctr_unsupported(k, "unreadable BOSS property buffer");
        if (!props) {
            props = calloc(1, sizeof *props);
            if (!props)
                return ctr_unsupported(k, "cannot allocate BOSS property state");
            k->s->state = props;
            k->s->o.drop = boss_properties_drop;
        }
        memcpy(props->data[index], bytes, sizeof bytes);
        props->written[index] = true;
    } else {
        if (!props || !props->written[index])
            return ctr_unsupported(k, "BOSS property has not been written in this session");
        if (!ctr_write(addr, props->data[index], sizeof bytes))
            return ctr_unsupported(k, "unwritable BOSS property buffer");
        k->cmd[2] = sizeof bytes;
    }
    ctr_reply(k, CTR_OK, put ? 1u : 2u);
    ctr_reply_mapped(k, 0);
    return 0;
}

/** @brief https://3dbrew.org/wiki/BOSSU:CancelTask and https://3dbrew.org/wiki/BOSSU:GetTaskState.
 * https://3dbrew.org/wiki/BOSSU:UnregisterTask uses a step ID and the same mapped task ID.
 * No tasks are registered on this offline console: https://3dbrew.org/wiki/BOSS_Services#Errors.
 */
static int boss_missing_task(ctr_call *k, uint32_t normal)
{
    uint32_t n = k->cmd[1];
    uint8_t end;
    if (!k->s->state || k->r.mapped_count != 1 ||
        k->r.mapped[0].perm != 1 || n < 2 || n != k->r.mapped[0].size ||
        !ctr_read(k->r.mapped[0].addr + n - 1, &end, 1) || end)
        return ctr_unsupported(k, "expected an initialized BOSS session and terminated task ID");
    for (uint32_t i = 2; i <= normal; i++)
        k->cmd[i] = 0;
    ctr_reply(k, 0xC8A0F833u, normal);
    ctr_reply_mapped(k, 0);
    return 0;
}

static int boss_task(ctr_call *k)
{
    uint32_t h = k->cmd[0];
    bool state = h == 0x00200082u;
    bool unregister = h == 0x000C0082u && k->cmd[2] <= 0xFF;
    if (!state && !unregister && h != 0x001E0042u)
        return ctr_unsupported(k, "expected an initialized BOSS session and terminated task ID");
    return boss_missing_task(k, state ? 4 : 1);
}

/** @brief BOSSU:GetTaskInterval, GetTaskCount, GetTaskServiceStatus, GetTaskResult,
 * GetTaskCommErrorCode, GetTaskStatus, GetTaskError, GetTaskInfo and GetTaskPriority.
 * An empty store has no entry to populate the scalar or context-property outputs.
 * See the per-command request/reply layouts and the BOSS Services error table on 3dbrew. */
static int boss_query_task(ctr_call *k)
{
    if (k->s->service == &ctr_srv_boss_u) {
        switch (k->cmd[0]) {
        case 0x00190042u:
        case 0x001A0042u:
        case 0x001B0042u:
        case 0x00340042u:
            return boss_missing_task(k, 2);
        case 0x00210042u:
        case 0x00220042u:
            return boss_missing_task(k, 4);
        case 0x002300C2u:
            if (k->cmd[2] <= 1 && k->cmd[3] <= 0xFF)
                return boss_missing_task(k, 2);
            break;
        case 0x00240082u:
            if (k->cmd[2] <= 0xFF)
                return boss_missing_task(k, 2);
            break;
        case 0x00250082u:
            if (k->cmd[2] <= 0xFF)
                return boss_missing_task(k, 1);
            break;
        }
    }
    return ctr_unsupported(k, "expected an initialized BOSS session and terminated task ID");
}

/** @brief BOSSU:GetNsDataHeaderInfo, ReadNsData, GetNsDataAdditionalInfo,
 * GetNsDataNewFlag and GetNsDataLastUpdate. An absent NS Data ID does not
 * write to the caller's buffer. See 3dbrew's BOSS Services error table. */
static int boss_query_data(ctr_call *k)
{
    uint32_t h = k->cmd[0], normal = 0, size = 0;
    if (k->s->service != &ctr_srv_boss_u || !k->s->state)
        return ctr_ipc_unknown(k->c, k->s, h);
    switch (h) {
    case 0x002700C2u: {
        static const uint32_t sizes[] = { 8, 4, 4, 4, 4, 4, 0x20 };
        uint32_t type = k->cmd[2];
        if (type < sizeof sizes / sizeof sizes[0] && k->cmd[3] == sizes[type]) {
            normal = 1;
            size = k->cmd[3];
        }
        break;
    }
    case 0x00280102u:
        if (k->cmd[3] <= INT32_MAX && k->cmd[4]) {
            normal = 3;
            size = k->cmd[4];
        }
        break;
    case 0x002A0040u:
    case 0x002C0040u:
        normal = 2;
        break;
    case 0x002D0040u:
        normal = 3;
        break;
    }
    if (!normal || (size && (k->r.mapped_count != 1 || k->r.mapped[0].perm != 2 ||
                             k->r.mapped[0].size != size)))
        return ctr_ipc_unknown(k->c, k->s, h);
    for (uint32_t i = 2; i <= normal; i++)
        k->cmd[i] = 0;
    ctr_reply(k, 0xC8A0F843u, normal);
    if (size)
        ctr_reply_mapped(k, 0);
    return 0;
}

/** @brief https://3dbrew.org/wiki/BOSSU:DeleteNsData and https://3dbrew.org/wiki/BOSS_Services#Errors.
 * No SpotPass content has been downloaded for the current program. */
static int boss_delete_data(ctr_call *k)
{
    if (!k->s->state || k->cmd[0] != 0x00260040u)
        return ctr_unsupported(k, "expected an initialized BOSS session and one NS data ID");
    return ctr_reply(k, 0xC8A0F843u, 1);
}

/// coverage: 3ds/ipc boss:U:0x0001 boss:U:0x000C boss:U:0x0014 boss:U:0x0016 boss:U:0x001E boss:U:0x0020 boss:U:0x0026
/// coverage: 3ds/ipc boss:U:0x0019 boss:U:0x001A boss:U:0x001B boss:U:0x0021 boss:U:0x0022 boss:U:0x0023 boss:U:0x0024 boss:U:0x0025 boss:U:0x0034
/// coverage: 3ds/ipc boss:U:0x0027 boss:U:0x0028 boss:U:0x002A boss:U:0x002C boss:U:0x002D
static const ctr_cmd boss_cmds[] = {
    { 0x0001, "InitializeSession", boss_initialize },
    { 0x0002, "SetStorageInfo", NULL },
    { 0x000B, "RegisterTask", NULL },
    { 0x000C, "UnregisterTask", boss_task },
    { 0x0014, "SendProperty", boss_property },
    { 0x0016, "ReceiveProperty", boss_property },
    { 0x0019, "GetTaskInterval", boss_query_task },
    { 0x001A, "GetTaskCount", boss_query_task },
    { 0x001B, "GetTaskServiceStatus", boss_query_task },
    { 0x001E, "CancelTask", boss_task },
    { 0x0020, "GetTaskState", boss_task },
    { 0x0021, "GetTaskResult", boss_query_task },
    { 0x0022, "GetTaskCommErrorCode", boss_query_task },
    { 0x0023, "GetTaskStatus", boss_query_task },
    { 0x0024, "GetTaskError", boss_query_task },
    { 0x0025, "GetTaskInfo", boss_query_task },
    { 0x0026, "DeleteNsData", boss_delete_data },
    { 0x0027, "GetNsDataHeaderInfo", boss_query_data },
    { 0x0028, "ReadNsData", boss_query_data },
    { 0x002A, "GetNsDataAdditionalInfo", boss_query_data },
    { 0x002C, "GetNsDataNewFlag", boss_query_data },
    { 0x002D, "GetNsDataLastUpdate", boss_query_data },
    { 0x0034, "GetTaskPriority", boss_query_task },
    { 0x0401, "InitializeSessionPrivileged", boss_initialize },
};

CTR_SERVICE_TABLE(boss, boss_cmds)
const ctr_service ctr_srv_boss_u = { "boss:U", boss_handle, boss_name };
const ctr_service ctr_srv_boss_p = { "boss:P", boss_handle, boss_name };

/** @brief Session-local empty containers, not certificates or TLS connections. */
typedef struct ssl_chain {
    uint32_t id;
    struct ssl_chain *next;
} ssl_chain;

typedef struct ssl_main {
    uint32_t last;
    ssl_chain *chains;
} ssl_main;

static void ssl_drop(ctr_obj *obj)
{
    ctr_session *session = (ctr_session *)obj;
    ssl_main *main = session->state;
    while (main->chains) {
        ssl_chain *chain = main->chains;
        main->chains = chain->next;
        free(chain);
    }
    free(main);
}

/** @brief https://3dbrew.org/wiki/SSLC:Initialize and libctru services/sslc.c sslcInit/sslcExit. */
static int ssl_initialize(ctr_call *k)
{
    if (k->cmd[0] != 0x00010002u || !k->r.has_pid || k->s->state)
        return ctr_unsupported(k, "expected a new SSL main session and process ID");
    k->s->state = calloc(1, sizeof(ssl_main));
    if (!k->s->state)
        return ctr_unsupported(k, "cannot allocate SSL session");
    k->s->o.drop = ssl_drop;
    return ctr_reply(k, CTR_OK, 1);
}

/** @brief https://3dbrew.org/wiki/SSLC:CreateRootCertChain, https://3dbrew.org/wiki/SSLC:DestroyRootCertChain
 * and https://3dbrew.org/wiki/SSL_Services (missing root-chain handle 0xD8A0B836). */
static int ssl_container(ctr_call *k)
{
    ssl_main *main = k->s->state;
    if (!main || (k->cmd[0] != 0x00030000u && k->cmd[0] != 0x00040040u))
        return ctr_unsupported(k, "expected main-session root chain request");
    if (k->r.id == 3) {
        ssl_chain *chain = main->last == UINT32_MAX ? NULL : malloc(sizeof *chain);
        if (!chain)
            return ctr_unsupported(k, "cannot allocate empty chain handle");
        chain->id = ++main->last;
        chain->next = main->chains;
        main->chains = chain;
        k->cmd[2] = chain->id;
        return ctr_reply(k, CTR_OK, 2);
    }
    ssl_chain **link = &main->chains;
    while (*link && (*link)->id != k->cmd[1])
        link = &(*link)->next;
    if (!*link)
        return ctr_reply(k, 0xD8A0B836u, 1);
    ssl_chain *chain = *link;
    *link = chain->next;
    free(chain);
    return ctr_reply(k, CTR_OK, 1);
}

/// coverage: 3ds/ipc ssl:C:0x0001 ssl:C:0x0003 ssl:C:0x0004
static const ctr_cmd ssl_cmds[] = {
    { 0x0001, "Initialize", ssl_initialize },
    { 0x0002, "CreateContext", NULL },
    { 0x0003, "CreateRootCertChain", ssl_container },
    { 0x0004, "DestroyRootCertChain", ssl_container },
    { 0x0005, "AddTrustedRootCA", NULL },
    { 0x0012, "InitializeConnectionSession", NULL },
};

CTR_SERVICE_TABLE(ssl, ssl_cmds)
const ctr_service ctr_srv_ssl_c = { "ssl:C", ssl_handle, ssl_name };

typedef struct uds_session {
    ctr_obj *buffer;
    ctr_event *changed;
} uds_session;

static void uds_drop(ctr_obj *obj)
{
    ctr_session *session = (ctr_session *)obj;
    uds_session *uds = session->state;
    if (uds) {
        ctr_obj_unref(uds->buffer);
        ctr_obj_unref(&uds->changed->o);
        free(uds);
        session->state = NULL;
    }
}

/** @brief https://3dbrew.org/wiki/NWMUDS:InitializeWithVersion and libctru services/uds.c
 * udsipc_InitializeWithVersion. No bindings or network exist on the offline console. */
static int uds_initialize(ctr_call *k)
{
    if (k->s->state || k->cmd[0] != 0x001B0302u || k->cmd[12] != 0x400 || k->cmd[13] ||
        k->r.handle_count != 1 || k->r.handles[0]->kind != CTR_K_MEMBLOCK)
        return ctr_unsupported(k, "expected a new UDS v0x400 session with shared memory");
    ctr_memblock *block = (ctr_memblock *)k->r.handles[0];
    if (!block->size || block->size != k->cmd[1] || block->my_perm || block->other_perm != 3)
        return ctr_unsupported(k, "UDS shared memory size or permissions");
    uds_session *uds = calloc(1, sizeof *uds);
    if (!uds || !(uds->changed = ctr_event_new(CTR_RESET_ONESHOT))) {
        free(uds);
        return ctr_unsupported(k, "cannot allocate UDS status event");
    }
    uds->buffer = &block->o;
    ctr_obj_ref(uds->buffer);
    k->s->state = uds;
    k->s->o.drop = uds_drop;
    ctr_obj *event = &uds->changed->o;
    ctr_reply_handles(k, CTR_OK, 1, &event, 1);
    if (!k->cmd[3]) {
        uds_drop(&k->s->o);
        return ctr_unsupported(k, "cannot share UDS status event");
    }
    k->cmd[2] = 0;
    return 0;
}

/** @brief https://3dbrew.org/wiki/NWMUDS:GetConnectionStatus specifies 0x30 zero bytes except status 3
 * immediately after initialization. https://3dbrew.org/wiki/NWMUDS:Finalize releases the session. */
static int uds_control(ctr_call *k)
{
    if (!k->s->state || k->r.normal || k->r.translate)
        return ctr_unsupported(k, "expected an initialized UDS session without parameters");
    if (k->r.id == 3) {
        uds_drop(&k->s->o);
        return ctr_reply(k, CTR_OK, 1);
    }
    if (k->r.id == 0x001A) {
        k->cmd[2] = 0;
        return ctr_reply(k, CTR_OK, 2);
    }
    k->cmd[2] = 3;
    for (unsigned i = 3; i < 14; i++)
        k->cmd[i] = 0;
    return ctr_reply(k, CTR_OK, 13);
}

/// coverage: 3ds/ipc nwm::UDS:0x0003 nwm::UDS:0x000B nwm::UDS:0x001A nwm::UDS:0x001B
static const ctr_cmd uds_cmds[] = {
    { 0x0001, "Initialize", NULL },
    { 0x0003, "Finalize", uds_control },
    { 0x000B, "GetConnectionStatus", uds_control },
    { 0x000F, "StartScan", NULL },
    { 0x0012, "Bind", NULL },
    { 0x001A, "GetChannel", uds_control },
    { 0x001B, "InitializeWithVersion", uds_initialize },
};

CTR_SERVICE_TABLE(uds, uds_cmds)
const ctr_service ctr_srv_uds = { "nwm::UDS", uds_handle, uds_name };

CTR_SERVICE_TABLE(soc, soc_cmds)
CTR_SERVICE_TABLE(http, http_cmds)

const ctr_service ctr_srv_soc_u = { "soc:U", soc_handle, soc_name };
const ctr_service ctr_srv_http_c = { "http:C", http_handle, http_name };

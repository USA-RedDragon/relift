#include "orbis_int.h"
#include "hle_handlers.h"

#include <errno.h>

enum { NET_AF_INET = 2, NET_AF_INET6 = 28, NET_EBADF = 9, NET_EINVAL = 22, NET_EAFNOSUPPORT = 47 };

const char *rl_orbis_sys_socket(const rl_orbis_call *k, int64_t *result)
{
    enum { BSD_SOCK_DGRAM = 2, BSD_IPPROTO_UDP = 17 };
    int32_t domain = (int32_t)k->a[0], type = (int32_t)k->a[1], protocol = (int32_t)k->a[2];
    if (domain != NET_AF_INET || type != BSD_SOCK_DGRAM || (protocol && protocol != BSD_IPPROTO_UDP))
        return "socket: only plain AF_INET/SOCK_DGRAM with protocol 0 or UDP is modeled";
    int error;
    rl_net_sock *socket = rl_net_udp_open(&error);
    if (!socket) {
        *result = -(error == ENOBUFS ? RL_ORBIS_ENOBUFS : rl_orbis_errno_from_host(error));
        return NULL;
    }
    int fd = rl_orbis_fd_install_socket(socket);
    if (fd < 0)
        rl_net_close(socket);
    *result = fd;
    return NULL;
}

enum { BSD_SOCKADDR_IN_SIZE = 16, BSD_SOCKADDR_MAX = 255, BSD_EADDRINUSE = 48, BSD_EADDRNOTAVAIL = 49 };
static const uint32_t loopback_v4 = UINT32_C(0x7f000001);

typedef struct bind_args {
    uint8_t bytes[BSD_SOCKADDR_MAX];
    uint32_t len;
    const char *stop;
} bind_args;

static int64_t bind_socket(rl_net_sock *socket, void *arg)
{
    bind_args *a = arg;
    if (a->len != BSD_SOCKADDR_IN_SIZE)
        return -RL_ORBIS_EINVAL;
    const uint8_t *b = a->bytes;
    uint32_t ip = (uint32_t)b[4] << 24 | (uint32_t)b[5] << 16 | (uint32_t)b[6] << 8 | b[7];
    if (b[1] != NET_AF_INET || ip != loopback_v4) {
        a->stop = "bind: only an IPv4 127.0.0.1 address is modeled";
        return 0;
    }
    int error;
    uint16_t port = (uint16_t)((unsigned)b[2] << 8 | b[3]);
    if (rl_net_bind(socket, ip, port, &error))
        return 0;
    switch (error) {
    case EADDRINUSE: return -BSD_EADDRINUSE;
    case EADDRNOTAVAIL: return -BSD_EADDRNOTAVAIL;
    case ENOBUFS: return -RL_ORBIS_ENOBUFS;
    default: return -rl_orbis_errno_from_host(error);
    }
}

const char *rl_orbis_sys_bind(const rl_orbis_call *k, int64_t *result)
{
    if (rl_orbis_fd_is_local_stream((int32_t)k->a[0]))
        return "bind: addressed operations on local stream pairs are not modeled";
    bind_args a = { .len = (uint32_t)k->a[2] };
    if (a.len < 2)
        *result = -RL_ORBIS_EINVAL;
    else if (a.len > sizeof a.bytes)
        *result = -RL_ORBIS_ENAMETOOLONG;
    else if (!rl_orbis_guest_accessible(k->a[1], a.len, RL_VM_R) || !rl_orbis_read(k->a[1], a.bytes, a.len))
        *result = -RL_ORBIS_EFAULT;
    else
        *result = rl_orbis_fd_visit_socket((int32_t)k->a[0], bind_socket, &a);
    return a.stop;
}

static int64_t socket_address(rl_net_sock *socket, void *arg)
{
    uint32_t ip;
    uint16_t port;
    if (!rl_net_local(socket, &ip, &port))
        return -RL_ORBIS_EIO;
    uint8_t *b = arg;
    b[0] = BSD_SOCKADDR_IN_SIZE;
    b[1] = NET_AF_INET;
    b[2] = (uint8_t)(port >> 8);
    b[3] = (uint8_t)port;
    b[4] = (uint8_t)(ip >> 24);
    b[5] = (uint8_t)(ip >> 16);
    b[6] = (uint8_t)(ip >> 8);
    b[7] = (uint8_t)ip;
    return 0;
}

int64_t rl_orbis_sys_getsockname(const rl_orbis_call *k)
{
    if (rl_orbis_fd_is_local_stream((int32_t)k->a[0]))
        rl_orbis_stop("orbis-net", "getsockname: local stream pair addresses are not modeled");
    uint32_t len;
    uint64_t addr = k->a[1], len_addr = k->a[2];
    if (!rl_orbis_guest_accessible(len_addr, sizeof len, RL_VM_R) || !rl_orbis_read(len_addr, &len, sizeof len))
        return -RL_ORBIS_EFAULT;
    uint8_t bytes[BSD_SOCKADDR_IN_SIZE] = { 0 };
    int64_t result = rl_orbis_fd_visit_socket((int32_t)k->a[0], socket_address, bytes);
    if (result < 0)
        return result;
    if (len > sizeof bytes)
        len = sizeof bytes;
    if (len && (!rl_orbis_guest_accessible(addr, len, RL_VM_W) || !rl_orbis_write(addr, bytes, len)))
        return -RL_ORBIS_EFAULT;
    if (!rl_orbis_guest_accessible(len_addr, sizeof len, RL_VM_W) || !rl_orbis_write(len_addr, &len, sizeof len))
        return -RL_ORBIS_EFAULT;
    return 0;
}

static uint64_t net_errno_addr(const char *name)
{
    rl_orbis_thread *thread = rl_orbis_self();
    if (!thread)
        rl_orbis_stop("orbis-net", "%s: no current guest thread", name);
    return rl_orbis_thread_handle(thread) + RL_ORBIS_TCB_NET_ERRNO;
}

static uint64_t net_error(uint32_t error, const char *name)
{
    const uint64_t addr = net_errno_addr(name);
    if (!rl_orbis_guest_accessible(addr, sizeof error, RL_VM_W) || !rl_orbis_write(addr, &error, sizeof error))
        rl_orbis_stop("orbis-net", "%s: unwritable guest network errno", name);
    return UINT32_C(0x80410100) + error;
}

enum { NET_POOL_SLOTS = 32 };
static pthread_mutex_t pool_lock = PTHREAD_MUTEX_INITIALIZER;
static struct net_pool {
    uint32_t id, size;
} pools[NET_POOL_SLOTS];
static uint32_t next_pool = 0xbb9;

void rl_orbis_net_pool_reset(void)
{
    pthread_mutex_lock(&pool_lock);
    memset(pools, 0, sizeof pools);
    next_pool = 0xbb9;
    pthread_mutex_unlock(&pool_lock);
}

static struct net_pool *net_pool_find(uint32_t id)
{
    for (unsigned i = 0; i < NET_POOL_SLOTS; ++i)
        if (pools[i].id == id)
            return pools + i;
    return NULL;
}

bool rl_orbis_net_pool_live(uint32_t id)
{
    pthread_mutex_lock(&pool_lock);
    const struct net_pool *slot = id ? net_pool_find(id) : NULL;
    bool live = slot && slot->size;
    pthread_mutex_unlock(&pool_lock);
    return live;
}

uint64_t h_sceNetPoolCreate(rl_orbis_call *k)
{
    const char *api = "sceNetPoolCreate";
    int32_t size = (int32_t)k->a[1];
    if (size <= 0)
        return net_error(NET_EINVAL, api);
    char name[256];
    if ((uint32_t)k->a[2] || !k->a[0] || !rl_orbis_read_cstr(k->a[0], name, sizeof name))
        rl_orbis_stop("orbis-net", "%s: name=%s flags=%s", api, !k->a[0] ? "null" : "provided",
                      (uint32_t)k->a[2] ? "nonzero" : "zero");
    pthread_mutex_lock(&pool_lock);
    struct net_pool *slot = net_pool_find(0);
    uint32_t id = 0;
    if (slot && next_pool <= INT32_MAX) {
        id = next_pool++;
        *slot = (struct net_pool){id, (uint32_t)size};
    }
    pthread_mutex_unlock(&pool_lock);
    if (!id)
        return net_error(23, api);
    return id;
}

uint64_t h_sceNetPoolDestroy(rl_orbis_call *k)
{
    uint32_t id = (uint32_t)k->a[0];
    pthread_mutex_lock(&pool_lock);
    struct net_pool *slot = id ? net_pool_find(id) : NULL;
    if (slot)
        *slot = (struct net_pool){0};
    pthread_mutex_unlock(&pool_lock);
    return slot ? 0 : net_error(NET_EBADF, "sceNetPoolDestroy");
}

uint64_t h_sceNetRecv(rl_orbis_call *k)
{
    rl_orbis_stop_import_args(k->a, "orbis-net", "sceNetRecv", "socket receive state is not modeled");
}

uint64_t h_sceNetSend(rl_orbis_call *k)
{
    rl_orbis_stop_import_args(k->a, "orbis-net", "sceNetSend", "socket send state is not modeled");
}

uint64_t h_sceNetErrnoLoc(rl_orbis_call *k)
{
    (void)k;
    return net_errno_addr("sceNetErrnoLoc");
}

uint64_t h_sceNetSocketClose(rl_orbis_call *k)
{
    (void)k;
    return net_error(NET_EBADF, "sceNetSocketClose");
}

/** @brief Reject positive absent socket IDs in the measured query modes only.
 * obSCEne de5efc40, report-20261018-gt14-census.log:2517-2536.
 * The offline runtime owns no socket IDs. This does not implement enumeration,
 * a success record, or unmeasured errno side effects.
 */
uint64_t h_sceNetGetSockInfo(rl_orbis_call *k)
{
    const int32_t id = (int32_t)k->a[0];
    const uint32_t count = (uint32_t)k->a[2];
    if (id <= 0 || (count != 1 && count != 4) || (uint32_t)k->a[3] || !k->a[1] ||
        !rl_orbis_guest_accessible(k->a[1], 0x200, RL_VM_W))
        rl_orbis_stop("orbis-net", "sceNetGetSockInfo: unsupported socket query");
    return UINT32_C(0x80410109);
}

static bool decimal_digit(char c)
{
    return c >= '0' && c <= '9';
}

static bool parse_v4(const char *text, uint8_t out[4], bool plain)
{
    for (unsigned i = 0; i < 4; ++i) {
        if (!decimal_digit(*text) || (*text == '0' && decimal_digit(text[1])))
            return false;
        unsigned value = 0;
        do {
            value = value * 10 + (unsigned)(*text++ - '0');
            if (value > 255)
                return false;
        } while (decimal_digit(*text));
        out[i] = (uint8_t)value;
        if (i != 3) {
            if (*text != '.')
                return false;
            ++text;
        }
    }
    return !*text || (plain && text[0] == ' ' && !text[1]);
}

static int hex_digit(char c)
{
    if (decimal_digit(c))
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

static bool parse_v6(const char *text, uint8_t out[16])
{
    size_t length = 0, compressed = 16;
    if (*text == ':') {
        if (text[1] != ':')
            return false;
        text += 2;
        compressed = 0;
    }
    while (*text) {
        const char *start = text;
        unsigned word = 0;
        int digit;
        while ((digit = hex_digit(*text)) >= 0) {
            if (text - start == 4)
                return false;
            word = (word << 4) | (unsigned)digit;
            ++text;
        }
        if (text == start)
            return false;
        if (*text == '.') {
            if (length > 12 || !parse_v4(start, out + length, false))
                return false;
            length += 4;
            break;
        }
        if (length == 16)
            return false;
        out[length++] = (uint8_t)(word >> 8);
        out[length++] = (uint8_t)word;
        if (!*text)
            break;
        if (*text++ != ':' || !*text)
            return false;
        if (*text == ':') {
            if (compressed != 16 || length == 16)
                return false;
            compressed = length;
            ++text;
        }
    }
    if (compressed == 16)
        return length == 16;
    if (length == 16)
        return false;
    const size_t gap = 16 - length;
    memmove(out + compressed + gap, out + compressed, length - compressed);
    memset(out + compressed, 0, gap);
    return true;
}

uint64_t h_sceNetInetPton(rl_orbis_call *k)
{
    const char *name = "sceNetInetPton";
    const uint32_t family = (uint32_t)k->a[0];
    if (family != NET_AF_INET && family != NET_AF_INET6)
        return net_error(NET_EAFNOSUPPORT, name);
    if (!k->a[1])
        return net_error(NET_EINVAL, name);
    char text[48];
    bool terminated = false;
    for (size_t i = 0; i < sizeof text; ++i) {
        const uint64_t addr = k->a[1] + i;
        if (!rl_orbis_guest_accessible(addr, 1, RL_VM_R) || !rl_orbis_read(addr, text + i, 1))
            rl_orbis_stop("orbis-net", "%s: unreadable address text", name);
        if (!text[i]) {
            terminated = true;
            break;
        }
    }
    if (!terminated)
        return 0;
    uint8_t out[16];
    const bool v4 = family == NET_AF_INET;
    if (!(v4 ? parse_v4(text, out, true) : parse_v6(text, out)))
        return 0;
    const size_t count = v4 ? 4 : sizeof out;
    if (k->a[2] && (!rl_orbis_guest_accessible(k->a[2], count, RL_VM_W) || !rl_orbis_write(k->a[2], out, count)))
        rl_orbis_stop("orbis-net", "%s: unwritable address output", name);
    return 1;
}

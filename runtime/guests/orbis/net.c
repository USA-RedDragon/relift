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
    *result = fd < 0 ? -RL_ORBIS_EMFILE : fd;
    return NULL;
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

uint64_t h_sceNetPoolCreate(rl_orbis_call *k)
{
    rl_orbis_stop_import_args(k->a, "orbis-net", "sceNetPoolCreate", "local network pools are not modeled");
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

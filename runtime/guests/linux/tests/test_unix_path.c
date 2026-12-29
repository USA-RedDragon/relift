#ifdef _WIN32
#include <winsock2.h>
#endif

#include "arm64.h"
#include "compat.h"
#include "hostio.h"
#include "linux_priv.h"
#include "lxmisc.h"
#include "runner.h"

#include <string.h>

static const rl_linux_segment segments[] = {
    { 0x400000, L_PAGE, 0, L_PAGE, RL_LINUX_RX },
    { 0x401000, 2 * L_PAGE, L_PAGE, L_PAGE, RL_LINUX_RW },
};
static uint8_t image[2 * L_PAGE];
static const uint8_t image_id[32] = { 0 };
static const rl_linux_module modules[] = {
    {
        .name = "prog",
        .role = RL_LINUX_MAIN,
        .file = image,
        .file_size = sizeof image,
        .segments = segments,
        .segment_count = 2,
        .base = 0x400000,
        .span = 3 * L_PAGE,
        .entry = 0x400000,
        .phdr = 0x400040,
        .phent = 56,
        .phnum = 3,
    },
};
static rl_linux_program prog = {
    .name = "prog",
    .exec_path = "/bin/prog",
    .modules = modules,
    .module_count = 1,
    .code_lo = 0x400000,
    .code_hi = 0x403000,
    .stack_size = 0x800000,
    .hwcap = 0xfb,
    .image_id = image_id,
};

static char *g_args[] = { "prog" };

static rl_ctx *boot(void)
{
    memset(image, 0, sizeof image);
    rl_ctx *c = NULL;
    if (lx_start(&prog, 1, g_args, &c) != 0)
        return NULL;
    return c;
}

static int64_t sys(rl_ctx *c, uint32_t nr, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5)
{
    c->x[0] = a0;
    c->x[1] = a1;
    c->x[2] = a2;
    c->x[3] = a3;
    c->x[4] = a4;
    c->x[5] = a5;
    c->x[8] = nr;
    int rc = rl_svc(c, rl_mem_base(), 0);
    return rc == RL_PENDING ? INT64_MIN : (int64_t)c->x[0];
}

static uint8_t *at(uint64_t a) { return rl_mem_base() + a; }

static uint32_t rd32(uint64_t a)
{
    uint32_t v;
    memcpy(&v, at(a), 4);
    return v;
}

TEST(unix_stream_guest_path_and_payload)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    const uint64_t name = 0x401000, peer = 0x401100, size = 0x401200, buf = 0x401300;
    int written = snprintf((char *)at(name + 2), 108, "%s/rlux-%d", t_tmpdir(), (int)hio_pid());
    CHECK(written > 0 && written < 108);
    at(name)[0] = 1;
    uint32_t n = (uint32_t)written + 3;
    int64_t server = sys(c, NR_socket, 1, 1, 0, 0, 0, 0);
#ifdef _WIN32
    if (server == -L_EAFNOSUPPORT && GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "wine_get_version")) {
        WSADATA data;
        CHECK_EQ(WSAStartup(MAKEWORD(2, 2), &data), 0);
        SOCKET probe = socket(AF_UNIX, SOCK_STREAM, 0);
        int err = probe == INVALID_SOCKET ? WSAGetLastError() : 0;
        if (probe != INVALID_SOCKET)
            closesocket(probe);
        WSACleanup();
        if (err == WSAEAFNOSUPPORT) {
            t_skip("Wine Winsock returned WSAEAFNOSUPPORT for AF_UNIX streams");
            return;
        }
    }
#endif
    CHECK(server >= 0);
    uint64_t s = (uint64_t)server;
    CHECK_EQ(sys(c, NR_bind, s, name, n, 0, 0, 0), 0);
    uint32_t cap = 110;
    memcpy(at(size), &cap, 4);
    CHECK_EQ(sys(c, NR_getsockname, s, peer, size, 0, 0, 0), 0);
    CHECK(rd32(size) == n && !memcmp(at(peer), at(name), n));
    CHECK_EQ(sys(c, NR_listen, s, 1, 0, 0, 0, 0), 0);
    int64_t client = sys(c, NR_socket, 1, 1, 0, 0, 0, 0);
    CHECK(client >= 0);
    uint64_t fd = (uint64_t)client;
    CHECK_EQ(sys(c, NR_connect, fd, name, n, 0, 0, 0), 0);
    memset(at(peer), 0, cap);
    memcpy(at(size), &cap, 4);
    CHECK_EQ(sys(c, NR_getpeername, fd, peer, size, 0, 0, 0), 0);
    CHECK(rd32(size) == n && !memcmp(at(peer), at(name), n));
    memcpy(at(size), &cap, 4);
    memset(at(peer), 0xff, cap);
    int64_t accepted = sys(c, NR_accept, s, peer, size, 0, 0, 0);
    CHECK(accepted >= 0 && rd32(size) == 2 && at(peer)[0] == 1 && !at(peer)[1] && at(peer)[2] == 0xff);
    uint64_t a = (uint64_t)accepted;
    memcpy(at(buf), "ping", 4);
    CHECK_EQ(sys(c, NR_sendto, fd, buf, 4, 0, 0, 0), 4);
    CHECK_EQ(sys(c, NR_recvfrom, a, buf + 8, 4, 0, 0, 0), 4);
    CHECK(!memcmp(at(buf + 8), "ping", 4));
    CHECK_EQ(sys(c, NR_shutdown, fd, 1, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_recvfrom, a, buf, 4, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_close, a, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_close, fd, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_close, s, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_unlinkat, (uint64_t)L_AT_FDCWD, name + 2, 0, 0, 0, 0), 0);
}

TEST(unix_seqpacket_records_and_peer)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    const uint64_t pair = 0x401000, len = pair + 8, value = len + 8, data = value + 32;
    const uint64_t hdr = data + 32, vec = hdr + 64;
    int64_t rc = sys(c, NR_socketpair, 1, 5, 0, pair, 0, 0);
#if defined(__APPLE__)
    if (rc == -L_EPROTONOSUPPORT || rc == -L_ESOCKTNOSUPPORT || rc == -L_EPROTOTYPE) {
        t_skip("Darwin has no AF_UNIX SOCK_SEQPACKET pair");
        return;
    }
#endif
    CHECK_EQ(rc, 0);
    uint64_t a = rd32(pair), b = rd32(pair + 4);
    uint32_t cap = 16;
    for (unsigned i = 0; i < 2; ++i) {
        memcpy(at(len), &cap, 4);
        memset(at(value), 0xff, cap);
        CHECK_EQ(sys(c, i ? NR_getpeername : NR_getsockname, b, value, len, 0, 0, 0), 0);
        CHECK_EQ(rd32(len), 2);
        CHECK_EQ(rd32(value), 0xffff0001u);
    }
    const uint32_t names[] = { 3, 38, 39 }, expect[] = { 5, 0, 1 };
    for (unsigned i = 0; i < 3; ++i) {
        memcpy(at(len), &cap, 4);
        CHECK_EQ(sys(c, NR_getsockopt, a, 1, names[i], value, len, 0), 0);
        CHECK_EQ(rd32(len), 4);
        CHECK_EQ(rd32(value), expect[i]);
    }
    memcpy(at(data), "abcdefgh", 8);
    CHECK_EQ(sys(c, NR_sendto, a, data, 5, 0, 0, 0), 5);
    CHECK_EQ(sys(c, NR_sendto, a, data + 5, 3, 0, 0, 0), 3);
    uint64_t iov[] = { data + 8, 2 }, msg[] = { 0, 0, vec, 1, 0, 0, 0 };
    memcpy(at(vec), iov, sizeof iov);
    memcpy(at(hdr), msg, sizeof msg);
    CHECK_EQ(sys(c, NR_recvmsg, b, hdr, 0x62, 0, 0, 0), 5);
    CHECK_EQ(rd32(hdr + 48), 0x20);
    CHECK(!memcmp(at(data + 8), "ab", 2));
    CHECK_EQ(sys(c, NR_recvmsg, b, hdr, 0x40, 0, 0, 0), 2);
    CHECK_EQ(rd32(hdr + 48), 0x20);
    CHECK_EQ(sys(c, NR_sendto, a, data, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_sendto, a, data, 1, 0, 0, 0), 1);
    CHECK_EQ(sys(c, NR_shutdown, a, 1, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_recvfrom, b, data + 8, 8, 0x100, 0, 0), 3);
    CHECK(!memcmp(at(data + 8), "fgh", 3));
    CHECK_EQ(sys(c, NR_recvfrom, b, data + 8, 8, 0x40, 0, 0), 0);
    CHECK_EQ(sys(c, NR_recvfrom, b, data + 8, 8, 0x40, 0, 0), 1);
    CHECK_EQ(at(data + 8)[0], 'a');
    CHECK_EQ(sys(c, NR_recvfrom, b, data + 8, 8, 0x40, 0, 0), 0);
    CHECK_EQ(sys(c, NR_close, b, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_recvfrom, a, data + 8, 8, 0x40, 0, 0), 0);
    CHECK_EQ(sys(c, NR_close, a, 0, 0, 0, 0, 0), 0);
}

/**
 * @file test_lxnet.c
 * @brief sendmmsg and recvmmsg on aarch64, through rl_svc, over a loopback
 * Unix datagram socket pair: the batch counts, msg_len, MSG_WAITFORONE, the
 * timeout and what it writes back, and the error order. The expected results
 * are the ones Linux 7.2 gives the same calls (oracle/mmsg.c of the lane that
 * added them).
 */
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

enum { MSG_DONTWAIT = 0x40 };

enum { VEC = 0x401000, IOV = 0x401400, BUF = 0x401600, TS = 0x401e00, SV = 0x401f00 };

/** @brief Fills entry i of a struct mmsghdr array at VEC with one iovec of len bytes at BUF + 32 * i. */
static void entry(int i, uint64_t len)
{
    uint64_t hdr[7] = { 0, 0, IOV + 16ull * (uint64_t)i, 1, 0, 0, 0 };
    uint64_t iov[2] = { BUF + 32ull * (uint64_t)i, len };
    memcpy(at(VEC + 64ull * (uint64_t)i), hdr, sizeof hdr);
    memset(at(VEC + 64ull * (uint64_t)i + 56), 0xee, 8);
    memcpy(at(IOV + 16ull * (uint64_t)i), iov, sizeof iov);
}

TEST(sendmmsg_sends_each_entry_and_writes_its_length)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    CHECK_EQ(sys(c, NR_socketpair, 1, 2, 0, SV, 0, 0), 0);
    int32_t sv[2];
    memcpy(sv, at(SV), 8);
    memcpy(at(BUF), "one", 3);
    memcpy(at(BUF + 32), "twotwo", 6);
    memcpy(at(BUF + 64), "333", 3);
    entry(0, 3);
    entry(1, 6);
    entry(2, 3);
    CHECK_EQ(sys(c, NR_sendmmsg, (uint64_t)sv[0], VEC, 3, 0, 0, 0), 3);
    CHECK_EQ(rd32(VEC + 56), 3);
    CHECK_EQ(rd32(VEC + 64 + 56), 6);
    CHECK_EQ(rd32(VEC + 128 + 56), 3);
    CHECK_EQ(rd32(VEC + 60), 0xeeeeeeeeu);
    CHECK_EQ(sys(c, NR_sendmmsg, (uint64_t)sv[0], VEC, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_sendmmsg, 999, VEC, 1, 0, 0, 0), -L_EBADF);
    CHECK_EQ(sys(c, NR_pipe2, SV + 8, 0, 0, 0, 0, 0), 0);
    int32_t p[2];
    memcpy(p, at(SV + 8), 8);
    CHECK_EQ(sys(c, NR_sendmmsg, (uint64_t)p[0], VEC, 1, 0, 0, 0), -L_ENOTSOCK);
    CHECK_EQ(sys(c, NR_sendmmsg, (uint64_t)sv[0], 8, 1, 0, 0, 0), -L_EFAULT);
    CHECK_EQ(sys(c, NR_sendmmsg, (uint64_t)sv[0], VEC, 1, 0x80000000u, 0, 0), -L_EINVAL);
    for (int i = 0; i < 4; i++)
        entry(i, 16);
    CHECK_EQ(sys(c, NR_recvmmsg, (uint64_t)sv[1], VEC, 2, MSG_DONTWAIT, 0, 0), 2);
    CHECK_EQ(rd32(VEC + 56), 3);
    CHECK_EQ(rd32(VEC + 64 + 56), 6);
    CHECK(memcmp(at(BUF + 32), "twotwo", 6) == 0);
    CHECK_EQ(sys(c, NR_recvmmsg, (uint64_t)sv[1], VEC, 4, 0x10000, 0, 0), 1);
    CHECK_EQ(rd32(VEC + 56), 3);
    CHECK(memcmp(at(BUF), "333", 3) == 0);
    CHECK_EQ(sys(c, NR_recvmmsg, (uint64_t)sv[1], VEC, 4, MSG_DONTWAIT, 0, 0), -L_EAGAIN);
}

TEST(recvmmsg_checks_its_timeout_first_and_writes_back_the_time_left)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    CHECK_EQ(sys(c, NR_socketpair, 1, 2, 0, SV, 0, 0), 0);
    int32_t sv[2];
    memcpy(sv, at(SV), 8);
    memcpy(at(BUF), "x", 1);
    entry(0, 1);
    CHECK_EQ(sys(c, NR_sendmmsg, (uint64_t)sv[0], VEC, 1, 0, 0, 0), 1);
    entry(0, 16);
    int64_t ts[2] = { 0, 50000000 };
    memcpy(at(TS), ts, sizeof ts);
    CHECK_EQ(sys(c, NR_recvmmsg, (uint64_t)sv[1], VEC, 1, 0, TS, 0), 1);
    memcpy(ts, at(TS), sizeof ts);
    CHECK(ts[0] == 0 && ts[1] > 0 && ts[1] <= 50000000);
    int64_t bad[2] = { 0, 1000000000 };
    memcpy(at(TS), bad, sizeof bad);
    CHECK_EQ(sys(c, NR_recvmmsg, (uint64_t)sv[1], VEC, 4, 0, TS, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_recvmmsg, 999, VEC, 4, 0, TS, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_recvmmsg, (uint64_t)sv[1], VEC, 4, 0, 8, 0), -L_EFAULT);
    CHECK_EQ(sys(c, NR_recvmmsg, 999, VEC, 4, 0, 0, 0), -L_EBADF);
    CHECK_EQ(sys(c, NR_pipe2, SV + 8, 0, 0, 0, 0, 0), 0);
    int32_t p[2];
    memcpy(p, at(SV + 8), 8);
    CHECK_EQ(sys(c, NR_recvmmsg, (uint64_t)p[0], VEC, 4, 0, 0, 0), -L_ENOTSOCK);
    CHECK_EQ(sys(c, NR_recvmmsg, (uint64_t)sv[1], VEC, 1, 0x80000000u, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_recvmmsg, (uint64_t)sv[1], VEC, 0, MSG_DONTWAIT, 0, 0), 0);
    memcpy(at(BUF), "y", 1);
    entry(0, 1);
    CHECK_EQ(sys(c, NR_sendmmsg, (uint64_t)sv[0], VEC, 1, 0, 0, 0), 1);
    CHECK_EQ(sys(c, NR_recvmmsg, (uint64_t)sv[1], 8, 1, MSG_DONTWAIT, 0, 0), -L_EFAULT);
}

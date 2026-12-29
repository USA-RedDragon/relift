/**
 * @file test_mq_wake.c
 * @brief Complete the only peer operation at the unlock preceding an unbounded queue wait.
 */
#if defined(__linux__)
#if defined(RL_MQ_PPC)
#include <relift/ppc/abi.h>
#elif defined(RL_MQ_RISCV)
#include "riscv/abi_riscv.h"
#elif defined(RL_MQ_O32)
#include "mips/abi_mips.h"
#define RL_MQ_MIPS 1
#elif defined(RL_MQ_MIPS64)
#include "mips64/abi_mips64.h"
#define RL_MQ_MIPS 1
#endif
#include "arch.h"
#include "gorder.h"
#include "ipcns.h"
#include "lxmisc.h"
#include "runner.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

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
static char g_dir[512];

/** @brief Removes the test's namespace directory. */
static void drop_dir(void)
{
    DIR *d = opendir(g_dir);
    if (d) {
        struct dirent *e;
        while ((e = readdir(d)) != NULL) {
            if (e->d_name[0] == '.')
                continue;
            char p[1024];
            snprintf(p, sizeof p, "%s/%s", g_dir, e->d_name);
            unlink(p);
        }
        closedir(d);
    }
    rmdir(g_dir);
}

static rl_ctx *boot(void)
{
    const char *t = getenv("TMPDIR");
    snprintf(g_dir, sizeof g_dir, "%s/rlipc-XXXXXX", t && *t ? t : ".");
    if (!mkdtemp(g_dir))
        return NULL;
    setenv("RELIFT_IPC_DIR", g_dir, 1);
    memset(image, 0, sizeof image);
    rl_ctx *c = NULL;
    if (lx_start(&prog, 1, g_args, &c) != 0)
        return NULL;
    return c;
}

enum { NAME = 0x401000, ATTR = NAME + 64, SEND = NAME + 128, RECEIVE = SEND + 16 };
static _Thread_local struct {
    rl_ctx *ctx;
    uint64_t fd, buffer;
    uint32_t nr;
    unsigned unlocks;
    int64_t result;
} peer;

void __real_ns_unlock(void);
void __wrap_ns_unlock(void);
void __wrap_ns_unlock(void)
{
    __real_ns_unlock();
    if (!peer.unlocks || --peer.unlocks)
        return;
    if (!peer.nr) {
        lx_signal_post(L_SIGUSR1, 0, 1, 0);
        return;
    }
    uint64_t a[6] = { peer.fd, peer.buffer, 1 };
    peer.result = lx_arch_syscall(peer.ctx, rl_mem_base(), peer.nr, a);
}

#if defined(RL_MQ_PPC) || defined(RL_MQ_RISCV) || defined(RL_MQ_MIPS)
static _Thread_local unsigned handled;
int __real_lx_arch_call_guest(rl_ctx *c, uint8_t *mem, uint64_t entry);
int __wrap_lx_arch_call_guest(rl_ctx *c, uint8_t *mem, uint64_t entry);
int __wrap_lx_arch_call_guest(rl_ctx *c, uint8_t *mem, uint64_t entry)
{
    if (c != peer.ctx || entry != 0x400100)
        return __real_lx_arch_call_guest(c, mem, entry);
    uint32_t nr;
    uint64_t args[6];
    lx_arch_sys_args(c, &nr, args);
    if (args[0] == (!strncmp(lx_arch_name, "mips", 4) ? 16 : L_SIGUSR1))
        handled++;
    return RL_OK;
}

static void interrupted(rl_ctx *c, uint32_t nr, const uint64_t a[6], bool sending)
{
    lx_sigaction act = { .handler = 0x400100 };
    CHECK_EQ(lx_sigaction_swap(L_SIGUSR1, &act, NULL), 0);
#if defined(RL_MQ_PPC)
    c->r[0] = nr;
    for (int i = 0; i < 6; i++)
        c->r[3 + i] = a[i];
#elif defined(RL_MQ_MIPS)
    lx_arch_sys_restart(c, nr, a);
#else
    c->x[17] = nr;
    memcpy(c->x + 10, a, 6 * sizeof *a);
#endif
    handled = 0;
    peer.ctx = c;
    peer.nr = 0;
    peer.unlocks = sending ? 2 : 1;
    CHECK_EQ(lx_syscall_entry(c, rl_mem_base()), RL_OK);
    CHECK_EQ(handled, 1);
#if defined(RL_MQ_PPC)
    CHECK_EQ(c->cr[3], 1);
    CHECK_EQ(c->r[3], L_EINTR);
#elif defined(RL_MQ_MIPS)
    CHECK_EQ(c->r[7], 1);
    CHECK_EQ(c->r[2], L_EINTR);
#else
    CHECK_EQ(c->x[10], lx_guest_ulong((uint64_t)-L_EINTR));
#endif
}
#endif

typedef struct mq_abi {
    const char *name;
    uint32_t open, send, send64, create;
} mq_abi;

static void wake(bool sending, bool time64)
{
    static const mq_abi calls[] = {
        { "aarch64", 180, 182, 0, L_O_CREAT },
        { "arm", 274, 276, 418, L_O_CREAT },
        { "i386", 277, 279, 418, L_O_CREAT },
        { "x86_64", 240, 242, 0, L_O_CREAT },
        { "ppc", 262, 264, 418, L_O_CREAT },
        { "riscv32", 180, 0, 418, L_O_CREAT },
        { "riscv64", 180, 182, 0, L_O_CREAT },
        { "mips", 4271, 4273, 4418, 0x100 },
        { "mipsel", 4271, 4273, 4418, 0x100 },
        { "mipsn32", 6234, 6236, 6418, 0x100 },
        { "mipsn32el", 6234, 6236, 6418, 0x100 },
        { "mips64", 5230, 5232, 0, 0x100 },
        { "mips64el", 5230, 5232, 0, 0x100 },
    };
    const mq_abi *abi = NULL;
    for (size_t i = 0; i < sizeof calls / sizeof calls[0]; i++)
        if (!strcmp(lx_arch_name, calls[i].name))
            abi = &calls[i];
    CHECK(abi != NULL);
    uint32_t send = time64 ? abi->send64 : abi->send;
    if (!send)
        return;
    rl_ctx *c = boot();
    CHECK(c != NULL);
    if (abi->open == 4271) {
        lx_arch_set_sp(c, lx_arch_sp(c) - 32);
        CHECK(lx_put_u32(lx_arch_sp(c) + 16, 0));
    }
    uint8_t *mem = rl_mem_base();
    strcpy((char *)mem + NAME, "wake");
    memset(mem + ATTR, 0, 64);
    for (unsigned i = 1; i <= 2; i++) {
        uint64_t field = ATTR + i * lx_arch_word;
        CHECK(lx_arch_word == 4 ? lx_put_u32(field, 1) : lx_put_u64(field, 1));
    }
    int64_t fd = lx_arch_syscall(c, mem, abi->open, (uint64_t[6]){ NAME, abi->create | L_O_RDWR, 0600, ATTR });
    CHECK(fd >= 0);
    uint64_t put[6] = { (uint64_t)fd, SEND, 1 }, take[6] = { (uint64_t)fd, RECEIVE, 1 };
    mem[SEND] = 42;
    if (sending)
        CHECK_EQ(lx_arch_syscall(c, mem, send, put), 0);
#if defined(RL_MQ_PPC) || defined(RL_MQ_RISCV) || defined(RL_MQ_MIPS)
    alarm(3);
    uint64_t *args = sending ? put : take;
    uint32_t nr = sending ? send : send + 1;
    args[4] = ATTR + 128;
    memset(mem + args[4], 0, 16);
#if defined(RL_MQ_MIPS)
#if defined(RL_MQ_O32)
    CHECK(lx_put_u32(lx_arch_sp(c) + 16, (uint32_t)args[4]));
#endif
    bool wide = time64 || lx_arch_word == 8;
    uint64_t nsec = args[4] + (wide ? 8 : 4);
    CHECK(wide ? lx_put_u64(nsec, 1000000000) : lx_put_u32(nsec, 1000000000));
    lx_arch_sys_restart(c, nr, args);
    CHECK_EQ(lx_syscall_entry(c, mem), RL_OK);
    CHECK_EQ(c->r[7], 1);
    CHECK_EQ(c->r[2], L_EINVAL);
    CHECK(wide ? lx_put_u64(nsec, 1) : lx_put_u32(nsec, 1));
    lx_arch_sys_restart(c, nr, args);
    CHECK_EQ(lx_syscall_entry(c, mem), RL_OK);
    CHECK_EQ(c->r[7], 1);
    CHECK_EQ(c->r[2], 145);
#if defined(RL_MQ_O32)
    CHECK(lx_put_u32(lx_arch_sp(c) + 16, 0));
#endif
#else
    CHECK_EQ(lx_arch_syscall(c, mem, nr, args), -L_ETIMEDOUT);
#endif
    args[4] = 0;
    interrupted(c, nr, args, sending);
    alarm(0);
#endif
    mem[SEND] = 77;
    peer.ctx = c;
    peer.fd = (uint64_t)fd;
    peer.nr = sending ? send + 1 : send;
    peer.buffer = sending ? RECEIVE : SEND;
    peer.result = -1;
    peer.unlocks = sending ? 2 : 1;
    alarm(3);
    int64_t r = lx_arch_syscall(c, mem, sending ? send : send + 1, sending ? put : take);
    alarm(0);
    CHECK_EQ(peer.result, sending ? 1 : 0);
    CHECK_EQ(r, sending ? 0 : 1);
    CHECK_EQ(mem[RECEIVE], sending ? 42 : 77);
    if (sending) {
        CHECK_EQ(lx_arch_syscall(c, mem, send + 1, take), 1);
        CHECK_EQ(mem[RECEIVE], 77);
    }
    drop_dir();
}

TEST(mq_wake_sender) { wake(true, false); }
TEST(mq_wake_receiver) { wake(false, false); }
TEST(mq_wake_sender_time64)
{
    if (lx_arch_word == 4)
        wake(true, true);
}
TEST(mq_wake_receiver_time64)
{
    if (lx_arch_word == 4)
        wake(false, true);
}
#endif

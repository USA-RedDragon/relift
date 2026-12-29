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
#include "compat.h"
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

static const mq_abi *queue_abi(void)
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
    for (size_t i = 0; i < sizeof calls / sizeof calls[0]; i++)
        if (!strcmp(lx_arch_name, calls[i].name))
            return &calls[i];
    return NULL;
}

static int64_t tree_attr_call(rl_ctx *c, uint64_t dir, uint64_t path, uint32_t flags, uint64_t attr, uint32_t size)
{
    uint32_t nr = 467;
#if defined(RL_MQ_MIPS)
    uint32_t open = queue_abi()->open;
    nr = open == 4271 ? 4467 : open == 6234 ? 6467 : 5467;
    if (nr == 4467 && !lx_put_u32(lx_arch_sp(c) + 16, size))
        return -L_EFAULT;
#endif
    return lx_arch_syscall(c, rl_mem_base(), nr, (uint64_t[6]){ dir, path, flags, attr, size });
}

TEST(open_tree_attr_checks_admin_before_empty_attributes)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    CHECK(queue_abi() != NULL);
#if defined(RL_MQ_O32)
    lx_arch_set_sp(c, lx_arch_sp(c) - 32);
#endif
    uint8_t *mem = rl_mem_base();
    memcpy(mem + NAME, ".", 2);
    memset(mem + ATTR, 0, 32);
    const uint32_t ids[3] = { 1000, 1000, 1000 };
    lx_cred_seed(ids, ids, NULL, 0, false);
    uint64_t cwd = (uint64_t)-100;
    CHECK(tree_attr_call(c, cwd, NAME, 0, 0, 0) >= 0);
    CHECK_EQ(tree_attr_call(c, cwd, NAME, 0, ATTR, 8), -L_EINVAL);
    CHECK_EQ(tree_attr_call(c, cwd, NAME, 0, ATTR, 8192), -L_E2BIG);
    CHECK_EQ(tree_attr_call(c, cwd, NAME, 0, ATTR, 32), -L_EPERM);
    lx_cred_seed(ids, ids, NULL, 0, true);
    CHECK(tree_attr_call(c, cwd, NAME, 0, ATTR, 32) >= 0);
    drop_dir();
}

#if defined(RL_MQ_MIPS) || defined(RL_MQ_PPC) || defined(RL_MQ_RISCV)
TEST(open_tree_attr_guest)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    CHECK(queue_abi() != NULL);
    uint32_t fcntl_nr = 25, close_nr = 57;
#if defined(RL_MQ_PPC)
    fcntl_nr = 55;
    close_nr = 6;
#elif defined(RL_MQ_MIPS)
    uint32_t open = queue_abi()->open;
    if (open == 4271)
        lx_arch_set_sp(c, lx_arch_sp(c) - 32);
    fcntl_nr = open == 4271 ? 4055 : open == 6234 ? 6070 : 5070;
    close_nr = open == 4271 ? 4006 : open == 6234 ? 6003 : 5003;
#endif
    uint8_t *mem = rl_mem_base();
    memcpy(mem + NAME, ".", 2);
    memset(mem + ATTR, 0, 32);
    uint64_t cwd = (uint64_t)-100;
    int64_t fd = tree_attr_call(c, cwd, NAME, 0x80000, 0, 0);
    CHECK(fd >= 0);
    uint64_t first = (uint64_t)fd;
    CHECK_EQ(lx_arch_syscall(c, mem, fcntl_nr, (uint64_t[6]){ first, 1 }), 1);
    int64_t status = lx_arch_syscall(c, mem, fcntl_nr, (uint64_t[6]){ first, 3 });
    CHECK(status >= 0 && (status & L_O_PATH));
    int64_t other = tree_attr_call(c, first, NAME + 1, 0x1000, 0, 0);
    CHECK(other >= 0 && other != fd);
    CHECK_EQ(lx_arch_syscall(c, mem, fcntl_nr, (uint64_t[6]){ (uint64_t)other, 1 }), 0);
    CHECK_EQ(lx_arch_syscall(c, mem, close_nr, (uint64_t[6]){ (uint64_t)other }), 0);
    CHECK_EQ(lx_arch_syscall(c, mem, close_nr, (uint64_t[6]){ first }), 0);
    CHECK_EQ(tree_attr_call(c, cwd, NAME, 0, 0, 32), -L_EINVAL);
    CHECK_EQ(tree_attr_call(c, cwd, NAME, 0, ATTR, 8), -L_EINVAL);
    CHECK_EQ(tree_attr_call(c, cwd, NAME, 0, ATTR, 8192), -L_E2BIG);
    CHECK_EQ(tree_attr_call(c, cwd, NAME, 4, 0, 0), -L_EINVAL);
    drop_dir();
}
#endif

#if defined(RL_MQ_MIPS)
TEST(mq_wake_mips_notification_and_signal_record)
{
    const mq_abi *abi = queue_abi();
    CHECK(abi != NULL);
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint8_t *mem = rl_mem_base();
    const uint32_t notify = abi->open + 4;
    const uint32_t wait = abi->open == 4271 ? 4197 : abi->open == 6234 ? 6126 : 5126;
    const uint64_t ev = 0x403000 - 64, mask = ATTR + 256, info = ATTR + 320, ts = ATTR + 512;
    const uint64_t value = UINT64_C(0x12345678fecaab89);
    const uint64_t sig = ev + lx_arch_word;
    if (abi->open == 4271) {
        lx_arch_set_sp(c, lx_arch_sp(c) - 32);
        CHECK(lx_put_u32(lx_arch_sp(c) + 16, 0));
    }
    strcpy((char *)mem + NAME, "notify");
    CHECK(lx_put_longs(ATTR, (int64_t[8]){ 0, 2, 16 }, 8));
    int64_t fd = lx_arch_syscall(c, mem, abi->open, (uint64_t[6]){ NAME, abi->create | L_O_RDWR, 0600, ATTR });
    CHECK(fd >= 0);
    CHECK_EQ(lx_arch_syscall(c, mem, abi->open + 1, (uint64_t[6]){ NAME }), 0);
    lx_cur()->blocked |= UINT64_C(1) << (L_SIGUSR1 - 1);
    uint64_t sub[6] = { (uint64_t)fd, ev }, clear[6] = { (uint64_t)fd };
    CHECK(lx_arch_word == 4 ? lx_put_u32(ev, (uint32_t)value) : lx_put_u64(ev, value));
    CHECK(lx_put_u32(sig, 16));
    CHECK(lx_put_u32(sig + 4, 1));
    CHECK_EQ(lx_arch_syscall(c, mem, notify, sub), 0);
    CHECK_EQ(lx_arch_syscall(c, mem, notify, sub), -L_EBUSY);
    CHECK_EQ(lx_arch_syscall(c, mem, notify, clear), 0);
    CHECK_EQ(lx_arch_syscall(c, mem, notify, (uint64_t[6]){ (uint64_t)fd, ev + 4 }), -L_EFAULT);
    CHECK_EQ(lx_arch_syscall(c, mem, notify, (uint64_t[6]){ UINT32_MAX, ev }), -L_EBADF);
    CHECK(lx_put_u32(sig + 4, 7));
    CHECK_EQ(lx_arch_syscall(c, mem, notify, sub), -L_EINVAL);
    CHECK(lx_put_u32(sig + 4, 0));
    CHECK(lx_put_u32(sig, 129));
    CHECK_EQ(lx_arch_syscall(c, mem, notify, sub), -L_EINVAL);
    CHECK(lx_put_u32(sig, 16));
    CHECK_EQ(lx_arch_syscall(c, mem, notify, sub), 0);
    CHECK_EQ(lx_arch_syscall(c, mem, notify, sub), -L_EBUSY);
    uint64_t put[6] = { (uint64_t)fd, SEND, 1 }, take[6] = { (uint64_t)fd, RECEIVE, 16 };
    CHECK_EQ(lx_arch_syscall(c, mem, abi->send, put), 0);
    CHECK(lx_put_bitmap(mask, (uint64_t[2]){ 1u << 15, 0 }, 16));
    uint64_t poll[6] = { mask, info, ts, 16 };
    memset(mem + ts, 0, 16);
    memset(mem + info, 0xa5, 129);
    CHECK_EQ(lx_arch_syscall(c, mem, wait, poll), 16);
    uint32_t header[3], from[2];
    uint64_t body = info + (lx_arch_word == 4 ? 12 : 16);
    CHECK(lx_get_u32s(info, header, 3));
    CHECK_EQ(header[0], 16);
    CHECK_EQ((int32_t)header[1], -4);
    CHECK_EQ(header[2], 0);
    CHECK(lx_get_u32s(body, from, 2));
    CHECK_EQ(from[0], lx.pid);
    CHECK_EQ(from[1], lx_cred_cur()->uid);
    int64_t payload;
    CHECK(lx_get_longs(body + 8, &payload, 1));
    CHECK_EQ(lx_guest_ulong((uint64_t)payload), lx_guest_ulong(value));
    CHECK_EQ(mem[info + 128], 0xa5);
    for (int i = 0; i < 2; i++) {
        CHECK_EQ(lx_arch_syscall(c, mem, abi->send + 1, take), 1);
        if (i) {
            CHECK_EQ(lx_arch_syscall(c, mem, notify, sub), 0);
            CHECK_EQ(lx_arch_syscall(c, mem, notify, clear), 0);
        }
        CHECK_EQ(lx_arch_syscall(c, mem, abi->send, put), 0);
        CHECK_EQ(lx_arch_syscall(c, mem, wait, poll), -L_EAGAIN);
    }
    CHECK(lx_put_u32(sig + 4, 2));
    CHECK(lx_arch_word == 4 ? lx_put_u32(ev, NAME) : lx_put_u64(ev, NAME));
    CHECK(lx_put_u32(sig, (uint32_t)fd));
    lx_arch_sys_restart(c, notify, sub);
    CHECK_EQ(lx_syscall_entry(c, mem), RL_OK);
    CHECK_EQ(c->r[7], 1);
    CHECK_EQ(c->r[2], 95);
    CHECK(lx_put_u32(sig, UINT32_MAX));
    CHECK_EQ(lx_arch_syscall(c, mem, notify, sub), -L_EBADF);
    drop_dir();
}
#endif

TEST(mq_wake_charge_and_descriptor_lifetime)
{
    const mq_abi *abi = queue_abi();
    CHECK(abi != NULL);
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint8_t *mem = rl_mem_base();
    uint32_t nonblock = abi->create == 0x100 ? 0x80 : L_O_NONBLOCK;
    uint64_t create[6] = { NAME, abi->create | L_O_RDWR, 0600, ATTR };
    uint64_t unlink_args[6] = { NAME };
    uint64_t info = ATTR + 64, change = ATTR + 144;
    int64_t attrs[8] = { 0, 1, 32 };
    CHECK(lx_put_longs(ATTR, attrs, 8));
    strcpy((char *)mem + NAME, "owner");
    lx.rlim[12][0] = 128;
    lx_cred *cr = lx_cred_cur();
    cr->uid = 100;
    cr->fsuid = 101;
    int64_t fd = lx_arch_syscall(c, mem, abi->open, create);
    CHECK(fd >= 0);
    int64_t copy = lx_dispatch(c, mem, NR_dup, (uint64_t[6]){ (uint64_t)fd });
    CHECK(copy >= 0);
    cr->effective = 0;
    cr->fsuid = 102;
    CHECK_EQ(lx_arch_syscall(c, mem, abi->open + 1, unlink_args), -L_EPERM);
    cr->fsuid = 101;
    CHECK_EQ(lx_arch_syscall(c, mem, abi->open + 1, unlink_args), 0);
    CHECK_EQ(lx_arch_syscall(c, mem, abi->open + 1, unlink_args), -L_ENOENT);
    strcpy((char *)mem + NAME, "bad/name");
    CHECK_EQ(lx_arch_syscall(c, mem, abi->open + 1, unlink_args), -L_EACCES);
    strcpy((char *)mem + NAME, "owner");
    uint64_t exchange[6] = { (uint64_t)copy, change, info };
    attrs[0] = 1;
    CHECK(lx_put_longs(change, attrs, 8));
    CHECK_EQ(lx_arch_syscall(c, mem, abi->open + 5, exchange), -L_EINVAL);
    attrs[0] = nonblock;
    memset(mem + info, 0xa5, 8 * lx_arch_word + 1);
    CHECK(lx_put_longs(change, attrs, 8));
    CHECK_EQ(lx_arch_syscall(c, mem, abi->open + 5, exchange), 0);
    CHECK(lx_get_longs(info, attrs, 8));
    CHECK_EQ(attrs[0], 0);
    CHECK_EQ(attrs[1], 1);
    CHECK_EQ(attrs[2], 32);
    CHECK_EQ(attrs[3], 0);
    for (unsigned i = 4; i < 8; i++)
        CHECK_EQ(attrs[i], 0);
    CHECK_EQ(mem[info + 8 * lx_arch_word], 0xa5);
    exchange[0] = (uint64_t)fd;
    exchange[1] = 0;
    CHECK_EQ(lx_arch_syscall(c, mem, abi->open + 5, exchange), 0);
    CHECK(lx_get_longs(info, attrs, 8));
    CHECK_EQ(attrs[0], nonblock);
    exchange[1] = change;
    exchange[2] = 0;
    attrs[0] = 0;
    CHECK(lx_put_longs(change, attrs, 8));
    CHECK_EQ(lx_arch_syscall(c, mem, abi->open + 5, exchange), 0);
    exchange[1] = 0;
    exchange[2] = info;
    CHECK_EQ(lx_arch_syscall(c, mem, abi->open + 5, exchange), 0);
    CHECK(lx_get_longs(info, attrs, 8));
    CHECK_EQ(attrs[0], 0);
    CHECK_EQ(lx_dispatch(c, mem, NR_close, (uint64_t[6]){ (uint64_t)fd }), 0);
    cr->fsuid = cr->euid = 102;
    CHECK_EQ(lx_arch_syscall(c, mem, abi->open, create), -L_EMFILE);
    CHECK_EQ(lx_dispatch(c, mem, NR_close, (uint64_t[6]){ (uint64_t)copy }), 0);
    CHECK_EQ(lx_arch_syscall(c, mem, abi->open + 5, exchange), -L_EBADF);
    CHECK(lx_arch_syscall(c, mem, abi->open, create) >= 0);
    drop_dir();
}

#if defined(RL_MQ_MIPS)
TEST(mq_wake_mips_sysv_message_control)
{
    const mq_abi *abi = queue_abi();
    CHECK(abi != NULL);
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint8_t *mem = rl_mem_base();
    uint32_t get = abi->open == 4271 ? 4399 : abi->open == 6234 ? 6066 : 5066;
    uint32_t send = get + 1, receive = get + 2, control = get + 3;
    uint64_t ds = NAME + 512, msg = NAME + 256;
    unsigned width = lx_arch_word, size = width == 4 ? 88 : 120, time = width == 4 ? 36 : 48;
    unsigned counts = time + 24, pids = counts + 3 * width;
    int64_t q = lx_arch_syscall(c, mem, get, (uint64_t[6]){ 0, 0600 });
    CHECK(q >= 0);
    uint32_t version = get == 4399 ? 0 : 0x100;
    uint64_t ctl[6] = { (uint64_t)q, version | 2, ds };
    memset(mem + ds, 0xa5, size + 1);
    CHECK_EQ(lx_arch_syscall(c, mem, control, ctl), 0);
    CHECK_EQ(mem[ds + size], 0xa5);
    CHECK_EQ(mem[ds + size - 1], 0);
    uint32_t mode, pid;
    uint64_t stamp;
    int64_t fields[3];
    CHECK(lx_get_u32(ds + 20, &mode));
    CHECK_EQ(mode, 0600);
    CHECK(lx_get_u64(ds + time, &stamp));
    CHECK_EQ(stamp, 0);
    CHECK(lx_get_u64(ds + time + 16, &stamp));
    CHECK(stamp > 0 && stamp < UINT64_C(1) << 33);
    CHECK(lx_get_longs(ds + counts, fields, 3));
    CHECK_EQ(fields[0], 0);
    CHECK_EQ(fields[1], 0);
    CHECK_EQ(fields[2], 16384);
    ctl[2] = 8;
    CHECK_EQ(lx_arch_syscall(c, mem, control, ctl), -L_EFAULT);
    ctl[1] = version | 1;
    CHECK_EQ(lx_arch_syscall(c, mem, control, ctl), -L_EFAULT);
    ctl[1] = 999;
    ctl[2] = ds;
    CHECK_EQ(lx_arch_syscall(c, mem, control, ctl), -L_EINVAL);
    uint64_t put[6] = { (uint64_t)q, msg, 4, 04000 }, take[6] = { (uint64_t)q, msg, 4, 0, 04000 };
    if (get == 4399) {
        lx_arch_set_sp(c, lx_arch_sp(c) - 32);
        CHECK(lx_put_u32(lx_arch_sp(c) + 16, 04000));
    }
    lx_arch_sys_restart(c, receive, take);
    CHECK_EQ(lx_syscall_entry(c, mem), RL_OK);
    CHECK_EQ(c->r[7], 1);
    CHECK_EQ(c->r[2], 35);
    memcpy(mem + msg + width, "abcd", 4);
    CHECK(lx_put_longs(msg, (int64_t[1]){ 7 }, 1));
    CHECK_EQ(lx_arch_syscall(c, mem, send, put), 0);
    CHECK(lx_put_longs(msg, (int64_t[1]){ 3 }, 1));
    CHECK_EQ(lx_arch_syscall(c, mem, send, put), 0);
    ctl[1] = version | 2;
    CHECK_EQ(lx_arch_syscall(c, mem, control, ctl), 0);
    CHECK(lx_get_u64(ds + time, &stamp));
    CHECK(stamp > 0 && stamp < UINT64_C(1) << 33);
    CHECK(lx_get_u32(ds + pids, &pid));
    CHECK_EQ(pid, lx.pid);
    CHECK(lx_get_longs(ds + counts, fields, 3));
    CHECK_EQ(fields[0], 8);
    CHECK_EQ(fields[1], 2);
    CHECK(lx_put_u32(ds + 20, 0640));
    CHECK(lx_put_longs(ds + counts + 2 * width, (int64_t[1]){ 8 }, 1));
    ctl[1] = version | 1;
    CHECK_EQ(lx_arch_syscall(c, mem, control, ctl), 0);
    CHECK_EQ(lx_arch_syscall(c, mem, send, put), -L_EAGAIN);
    take[2] = 1;
    take[3] = (uint64_t)-7;
    CHECK_EQ(lx_arch_syscall(c, mem, receive, take), -L_E2BIG);
    take[4] = 014000;
    if (get == 4399)
        CHECK(lx_put_u32(lx_arch_sp(c) + 16, 014000));
    CHECK_EQ(lx_arch_syscall(c, mem, receive, take), 1);
    CHECK(lx_get_longs(msg, fields, 1));
    CHECK_EQ(fields[0], 3);
    CHECK_EQ(mem[msg + width], 'a');
    take[2] = 4;
    take[3] = 0;
    CHECK_EQ(lx_arch_syscall(c, mem, receive, take), 4);
    CHECK(lx_get_longs(msg, fields, 1));
    CHECK_EQ(fields[0], 7);
    CHECK_EQ(memcmp(mem + msg + width, "abcd", 4), 0);
    ctl[1] = version | 2;
    CHECK_EQ(lx_arch_syscall(c, mem, control, ctl), 0);
    CHECK(lx_get_u32(ds + 20, &mode));
    CHECK_EQ(mode, 0640);
    CHECK(lx_get_longs(ds + counts, fields, 3));
    CHECK_EQ(fields[2], 8);
    CHECK(lx_get_u32(ds + pids + 4, &pid));
    CHECK_EQ(pid, lx.pid);
    CHECK(lx_get_u64(ds + time + 8, &stamp));
    CHECK(stamp > 0 && stamp < UINT64_C(1) << 33);
    if (version) {
        unsigned legacy_size = width == 4 ? 72 : 104;
        unsigned legacy_time = width == 4 ? 36 : 48;
        unsigned legacy_counts = legacy_time + 3 * width;
        unsigned shorts = legacy_counts + 2 * width;
        uint16_t limit;
        memset(mem + ds, 0xa5, legacy_size + 1);
        ctl[1] = 2;
        CHECK_EQ(lx_arch_syscall(c, mem, control, ctl), 0);
        CHECK_EQ(mem[ds + legacy_size], 0xa5);
        CHECK(lx_get_longs(ds + legacy_time, fields, 3));
        CHECK(fields[0] > 0 && fields[1] > 0 && fields[2] > 0);
        CHECK(lx_get_longs(ds + legacy_counts, fields, 2));
        CHECK_EQ(fields[0], 0);
        CHECK_EQ(fields[1], 8);
        CHECK(lx_get_u16(ds + shorts + 4, &limit));
        CHECK_EQ(limit, 8);
        CHECK(lx_get_u32(ds + shorts + 12, &pid));
        CHECK_EQ(pid, lx.pid);
        CHECK(lx_put_u16(ds + shorts + 4, 0));
        CHECK(lx_put_longs(ds + legacy_counts + width, (int64_t[1]){ 9 }, 1));
        ctl[1] = 1;
        CHECK_EQ(lx_arch_syscall(c, mem, control, ctl), 0);
        ctl[1] = version | 2;
        CHECK_EQ(lx_arch_syscall(c, mem, control, ctl), 0);
        CHECK(lx_get_longs(ds + counts, fields, 3));
        CHECK_EQ(fields[2], 9);
    } else {
        ctl[1] = 0x102;
        CHECK_EQ(lx_arch_syscall(c, mem, control, ctl), -L_EINVAL);
        ctl[1] = 2;
    }
    uint64_t index = (uint64_t)q % 32768;
    for (unsigned cmd = 11; cmd <= 13; cmd += 2)
        CHECK_EQ(lx_arch_syscall(c, mem, control, (uint64_t[6]){ index, version | cmd, ds }), q);
    for (unsigned cmd = 3; cmd <= 12; cmd += 9) {
        memset(mem + ds, 0xa5, 33);
        CHECK_EQ(lx_arch_syscall(c, mem, control, (uint64_t[6]){ 0, version | cmd, ds }), index);
        uint32_t info[8];
        CHECK(lx_get_u32s(ds, info, 8));
        CHECK_EQ(info[2], 8192);
        CHECK_EQ(info[3], 16384);
        uint16_t segments_count;
        CHECK(lx_get_u16(ds + 28, &segments_count));
        CHECK_EQ(segments_count, 65535);
        CHECK_EQ(mem[ds + 30], 0);
        CHECK_EQ(mem[ds + 32], 0xa5);
        if (cmd == 12)
            CHECK_EQ(info[0], 1);
    }
    CHECK_EQ(lx_arch_syscall(c, mem, control, (uint64_t[6]){ (uint64_t)q }), 0);
    CHECK_EQ(lx_arch_syscall(c, mem, control, ctl), -L_EINVAL);
    drop_dir();
}
#endif

static void wake(bool sending, bool time64)
{
    const mq_abi *abi = queue_abi();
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

#if defined(RL_MQ_MIPS)
TEST(mq_wake_mips_sysv_semaphore_control)
{
    const mq_abi *abi = queue_abi();
    CHECK(abi != NULL);
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint8_t *mem = rl_mem_base();
    uint32_t get = abi->open == 4271 ? 4393 : abi->open == 6234 ? 6062 : 5062;
    uint32_t ctl = get == 4393 ? 4394 : get + 2;
    uint32_t timed = get == 4393 ? 4420 : get == 6062 ? 6215 : 5214;
    uint32_t op = get == 4393 ? timed : get + 1;
    unsigned version = get == 4393 ? 0 : 0x100, width = lx_arch_word;
    unsigned shift = width == 8 && lx_arch_big ? 32 : 0;
    uint64_t ds = NAME + 512, vals = NAME + 256, ts = NAME + 320;
    int64_t id = lx_arch_syscall(c, mem, get, (uint64_t[6]){ 0, 2, 0600 });
    CHECK(id >= 0);
    uint64_t q = (uint64_t)id, idx = q % 32768;
    uint32_t mode;
    uint16_t v;
    int64_t times[2];
    for (unsigned ver = version;; ver = 0) {
        unsigned time = ver || !version ? (width == 4 ? 36 : 48) : (width == 4 ? 28 : 32);
        unsigned size = width == 4 ? 56 : 88;
        memset(mem + ds, 0xa5, size + 1);
        CHECK_EQ(lx_arch_syscall(c, mem, ctl, (uint64_t[6]){ q, 0, ver | 2, ds }), 0);
        CHECK_EQ(mem[ds + size], 0xa5);
        CHECK_EQ(mem[ds + size - 1], 0);
        CHECK(lx_get_u32(ds + 20, &mode));
        CHECK_EQ(mode, 0600);
        CHECK(lx_get_longs(ds + time, times, 2));
        CHECK_EQ(times[0], 0);
        CHECK(times[1] > 0);
        if (ver || !version) {
            int64_t n;
            CHECK(lx_get_longs(ds + time + 2 * width, &n, 1));
            CHECK_EQ(n, 2);
        } else {
            CHECK(lx_get_u16(ds + (width == 4 ? 52 : 80), &v));
            CHECK_EQ(v, 2);
        }
        CHECK(lx_put_u32(ds + 20, ver ? 0600 : 0640));
        CHECK_EQ(lx_arch_syscall(c, mem, ctl, (uint64_t[6]){ q, 0, ver | 1, ds }), 0);
        if (!ver)
            break;
    }
    if (!version)
        CHECK_EQ(lx_arch_syscall(c, mem, ctl, (uint64_t[6]){ q, 0, 0x102, ds }), -L_EINVAL);
    const unsigned pointers[] = { 1, 2, 13, 17 };
    for (size_t i = 0; i < sizeof pointers / sizeof *pointers; i++)
        CHECK_EQ(lx_arch_syscall(c, mem, ctl, (uint64_t[6]){ q, 0, version | pointers[i], 8 }), -L_EFAULT);
    CHECK_EQ(lx_arch_syscall(c, mem, ctl, (uint64_t[6]){ q, 0, 999 }), -L_EINVAL);
    CHECK_EQ(lx_arch_syscall(c, mem, ctl, (uint64_t[6]){ q, 0, 16, UINT64_C(32768) << shift }), -L_ERANGE);
    CHECK_EQ(lx_arch_syscall(c, mem, ctl, (uint64_t[6]){ q, 0, 16, UINT64_C(7) << shift }), 0);
    CHECK_EQ(lx_arch_syscall(c, mem, ctl, (uint64_t[6]){ q, 0, 12 }), 7);
    CHECK_EQ(lx_arch_syscall(c, mem, ctl, (uint64_t[6]){ q, 0, 11 }), lx.pid);
    CHECK_EQ(lx_arch_syscall(c, mem, ctl, (uint64_t[6]){ q, 0, 14 }), 0);
    CHECK_EQ(lx_arch_syscall(c, mem, ctl, (uint64_t[6]){ q, 0, 15 }), 0);
    CHECK(lx_put_u16(vals, 3) && lx_put_u16(vals + 2, 5));
    CHECK_EQ(lx_arch_syscall(c, mem, ctl, (uint64_t[6]){ q, 0, 17, vals }), 0);
    memset(mem + vals, 0, 6);
    CHECK_EQ(lx_arch_syscall(c, mem, ctl, (uint64_t[6]){ q, 0, 13, vals }), 0);
    CHECK(lx_get_u16(vals, &v) && v == 3);
    CHECK(lx_get_u16(vals + 2, &v) && v == 5);
    CHECK(lx_put_u16(vals, 2) && lx_put_u16(vals + 2, (uint16_t)-1) && lx_put_u16(vals + 4, 04000));
    uint64_t args[6] = { q, vals, 1 };
    CHECK_EQ(lx_arch_syscall(c, mem, op, args), -L_EFBIG);
    CHECK(lx_put_u16(vals, 0) && lx_put_u16(vals + 2, (uint16_t)-4));
    CHECK_EQ(lx_arch_syscall(c, mem, op, args), -L_EAGAIN);
    CHECK(lx_put_u16(vals + 4, 0));
    memset(mem + ts, 0, 16);
    args[3] = ts;
    CHECK_EQ(lx_arch_syscall(c, mem, timed, args), -L_EAGAIN);
    if (get == 6062)
        CHECK_EQ(lx_arch_syscall(c, mem, 6420, args), -L_EAGAIN);
    CHECK(lx_put_u16(vals + 2, (uint16_t)-3));
    args[3] = 0;
    CHECK_EQ(lx_arch_syscall(c, mem, op, args), 0);
    CHECK_EQ(lx_arch_syscall(c, mem, ctl, (uint64_t[6]){ q, 0, 12 }), 0);
    for (unsigned cmd = 18; cmd <= 20; cmd += 2) {
        CHECK_EQ(lx_arch_syscall(c, mem, ctl, (uint64_t[6]){ idx, 0, version | cmd, ds }), id);
        CHECK(lx_get_u32(ds + 20, &mode) && mode == 0640);
        CHECK(lx_get_longs(ds + (width == 4 ? 36 : 48), times, 2) && times[0] > 0);
    }
    for (unsigned cmd = 3; cmd <= 19; cmd += 16) {
        memset(mem + ds, 0xa5, 41);
        CHECK_EQ(lx_arch_syscall(c, mem, ctl, (uint64_t[6]){ 0, 0, version | cmd, ds }), idx);
        uint32_t info[10];
        CHECK(lx_get_u32s(ds, info, 10));
        CHECK_EQ(info[8], 32767);
        CHECK_EQ(mem[ds + 40], 0xa5);
        if (cmd == 19) {
            CHECK_EQ(info[7], 1);
            CHECK_EQ(info[9], 2);
        }
    }
    CHECK_EQ(lx_arch_syscall(c, mem, ctl, (uint64_t[6]){ q }), 0);
    CHECK_EQ(lx_arch_syscall(c, mem, ctl, (uint64_t[6]){ q, 0, version | 2, ds }), -L_EINVAL);
    drop_dir();
}
#endif

#if defined(RL_MQ_MIPS)
static uint32_t sysv_msgget_nr(void)
{
    const mq_abi *abi = queue_abi();
    return abi->open == 4271 ? 4399 : abi->open == 6234 ? 6066 : 5066;
}

TEST(mq_wake_mips_sysv_keyed_lookup)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint8_t *mem = rl_mem_base();
    uint32_t get = sysv_msgget_nr();
    const uint64_t key = 0x8badf00d;
    uint64_t lookup[6] = { key }, create[6] = { key, 03600 };
    CHECK_EQ(lx_arch_syscall(c, mem, get, lookup), -L_ENOENT);
    int64_t id = lx_arch_syscall(c, mem, get, create);
    CHECK(id >= 0);
    CHECK_EQ(lx_arch_syscall(c, mem, get, lookup), id);
    CHECK_EQ(lx_arch_syscall(c, mem, get, (uint64_t[6]){ key, 01600 }), id);
    CHECK_EQ(lx_arch_syscall(c, mem, get, create), -L_EEXIST);
    CHECK_EQ(lx_arch_syscall(c, mem, get + 3, (uint64_t[6]){ (uint64_t)id }), 0);
    CHECK_EQ(lx_arch_syscall(c, mem, get, lookup), -L_ENOENT);
    drop_dir();
}

static void removed_while_waiting(bool send)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint8_t *mem = rl_mem_base();
    uint32_t get = sysv_msgget_nr();
    int64_t id = lx_arch_syscall(c, mem, get, (uint64_t[6]){ 0, 0600 });
    CHECK(id >= 0);
    uint64_t q = (uint64_t)id, ds = NAME + 512;
    uint64_t a[6] = { q, NAME, 1 };
    CHECK(lx_put_longs(NAME, (int64_t[1]){ 1 }, 1));
    if (send) {
        uint32_t ver = get == 4399 ? 0 : 0x100;
        CHECK_EQ(lx_arch_syscall(c, mem, get + 3, (uint64_t[6]){ q, ver | 2, ds }), 0);
        CHECK(lx_put_longs(ds + (lx_arch_word == 4 ? 68 : 88), (int64_t[1]){ 1 }, 1));
        CHECK_EQ(lx_arch_syscall(c, mem, get + 3, (uint64_t[6]){ q, ver | 1, ds }), 0);
        CHECK_EQ(lx_arch_syscall(c, mem, get + 1, a), 0);
    } else if (get == 4399) {
        lx_arch_set_sp(c, lx_arch_sp(c) - 32);
        CHECK(lx_put_u32(lx_arch_sp(c) + 16, 0));
    }
    peer.ctx = c;
    peer.fd = q;
    peer.buffer = 0;
    peer.nr = get + 3;
    peer.result = -1;
    peer.unlocks = 1;
    lx_arch_sys_restart(c, get + (send ? 1 : 2), a);
    alarm(3);
    CHECK_EQ(lx_syscall_entry(c, mem), RL_OK);
    alarm(0);
    CHECK_EQ(peer.result, 0);
    CHECK_EQ(c->r[7], 1);
    CHECK_EQ(c->r[2], 36);
    drop_dir();
}

TEST(mq_wake_mips_sysv_removed_sender) { removed_while_waiting(true); }
TEST(mq_wake_mips_sysv_removed_receiver) { removed_while_waiting(false); }

TEST(mq_wake_mips_sysv_queue_capacity)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint8_t *mem = rl_mem_base();
    uint32_t get = sysv_msgget_nr();
    uint32_t ver = get == 4399 ? 0 : 0x100;
    uint64_t create[6] = { 0, 0600 }, info[6] = { 0, ver | 3, NAME };
    CHECK_EQ(lx_arch_syscall(c, mem, get + 3, info), 0);
    uint32_t cap;
    CHECK(lx_get_u32(NAME + 16, &cap));
    CHECK_EQ(cap, 32000);
    int64_t last = -1;
    for (uint32_t i = 0; i < cap; ++i) {
        last = lx_arch_syscall(c, mem, get, create);
        CHECK(last >= 0);
    }
    CHECK_EQ(lx_arch_syscall(c, mem, get, create), -L_ENOSPC);
    info[1] = ver | 12;
    CHECK_EQ(lx_arch_syscall(c, mem, get + 3, info), cap - 1);
    uint32_t used;
    CHECK(lx_get_u32(NAME, &used) && used == cap);
    uint64_t q = (uint64_t)last;
    CHECK(lx_put_longs(NAME, (int64_t[1]){ 7 }, 1));
    CHECK_EQ(lx_arch_syscall(c, mem, get + 1, (uint64_t[6]){ q, NAME, 1, 04000 }), 0);
    CHECK_EQ(lx_arch_syscall(c, mem, get + 3, (uint64_t[6]){ q }), 0);
    CHECK(lx_arch_syscall(c, mem, get, create) >= 0);
    drop_dir();
}
#endif

TEST(mq_wake_sender) { wake(true, false); }
TEST(mq_wake_receiver) { wake(false, false); }
TEST(mq_wake_sender_time64)
{
    if (lx_arch_word == 4)
        wake(true, true);
}
#if defined(RL_MQ_MIPS)
TEST(mq_wake_mips_sysv_shared_memory_control)
{
    const mq_abi *abi = queue_abi();
    CHECK(abi != NULL);
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint8_t *mem = rl_mem_base();
    uint32_t get = abi->open == 4271 ? 4395 : abi->open == 6234 ? 6028 : 5028;
    uint32_t ctl = get == 4395 ? 4396 : get + 2;
    uint32_t attach_nr = get == 4395 ? 4397 : get + 1, detach_nr = get == 4395 ? 4398 : get + 37;
    unsigned version = get == 4395 ? 0 : 0x100, width = lx_arch_word;
    unsigned size = width == 4 ? 72 : 112, off = width == 4 ? 36 : 48;
    uint64_t ds = NAME + 512;
    int64_t id = lx_arch_syscall(c, mem, get, (uint64_t[6]){ 0, 4095, 0600 });
    CHECK(id >= 0);
    uint64_t q = (uint64_t)id, idx = q % 32768;
    uint32_t mode, pid;
    int64_t fields[4], n;
    uint64_t stat[6] = { q, version | 2, ds };
    memset(mem + ds, 0xa5, size + 1);
    CHECK_EQ(lx_arch_syscall(c, mem, ctl, stat), 0);
    CHECK_EQ(mem[ds + size], 0xa5);
    CHECK_EQ(mem[ds + size - 1], 0);
    CHECK(lx_get_u32(ds + 20, &mode) && mode == 0600);
    CHECK(lx_get_longs(ds + off, fields, 4));
    CHECK_EQ(fields[0], 4095);
    CHECK_EQ(fields[1], 0);
    CHECK_EQ(fields[2], 0);
    CHECK(fields[3] > 0);
    CHECK(lx_get_u32(ds + off + 4 * width, &pid) && pid == (uint32_t)lx.pid);
    CHECK(lx_get_longs(ds + off + 4 * width + 8, &n, 1) && n == 0);
    CHECK(lx_put_u32(ds + 20, 0640));
    CHECK_EQ(lx_arch_syscall(c, mem, ctl, (uint64_t[6]){ q, version | 1, ds }), 0);
    for (unsigned cmd = 1; cmd <= 2; cmd++)
        CHECK_EQ(lx_arch_syscall(c, mem, ctl, (uint64_t[6]){ q, version | cmd, 8 }), -L_EFAULT);
    CHECK_EQ(lx_arch_syscall(c, mem, ctl, (uint64_t[6]){ q, 999, ds }), -L_EINVAL);
    CHECK_EQ(lx_arch_syscall(c, mem, ctl, (uint64_t[6]){ q, 11 }), 0);
    CHECK_EQ(lx_arch_syscall(c, mem, ctl, stat), 0);
    CHECK(lx_get_u32(ds + 20, &mode) && mode == (0640 | 02000));
    CHECK_EQ(lx_arch_syscall(c, mem, ctl, (uint64_t[6]){ q, 12 }), 0);
    int64_t first = lx_arch_syscall(c, mem, attach_nr, (uint64_t[6]){ q });
    CHECK(first > 0);
    mem[first + 17] = 23;
    int64_t second = lx_arch_syscall(c, mem, attach_nr, (uint64_t[6]){ q, 0, 010000 });
    CHECK(second > 0 && second != first);
    CHECK_EQ(mem[second + 17], 23);
    CHECK(!lx_put_u32((uint64_t)second, 1));
    CHECK_EQ(lx_arch_syscall(c, mem, ctl, stat), 0);
    CHECK(lx_get_u32(ds + 20, &mode) && mode == 0640);
    CHECK(lx_get_longs(ds + off, fields, 4) && fields[1] > 0);
    CHECK(lx_get_u32(ds + off + 4 * width + 4, &pid) && pid == (uint32_t)lx.pid);
    CHECK(lx_get_longs(ds + off + 4 * width + 8, &n, 1) && n == 2);
    CHECK_EQ(lx_arch_syscall(c, mem, detach_nr, (uint64_t[6]){ (uint64_t)second }), 0);
    if (version) {
        unsigned old_size = width == 4 ? 64 : 88;
        memset(mem + ds, 0xa5, old_size + 1);
        CHECK_EQ(lx_arch_syscall(c, mem, ctl, (uint64_t[6]){ q, 2, ds }), 0);
        CHECK_EQ(mem[ds + old_size], 0xa5);
        CHECK_EQ(mem[ds + old_size - 1], 0);
        uint32_t bytes;
        uint16_t attached;
        CHECK(lx_get_u32(ds + 28, &bytes) && bytes == 4095);
        CHECK(lx_get_longs(ds + 32, fields, 3) && fields[0] > 0 && fields[1] > 0 && fields[2] > 0);
        CHECK(lx_get_u32(ds + 32 + 3 * width, &pid) && pid == (uint32_t)lx.pid);
        CHECK(lx_get_u16(ds + 40 + 3 * width, &attached) && attached == 1);
        CHECK(lx_put_u32(ds + 20, 0600));
        CHECK_EQ(lx_arch_syscall(c, mem, ctl, (uint64_t[6]){ q, 1, ds }), 0);
    } else {
        CHECK_EQ(lx_arch_syscall(c, mem, ctl, (uint64_t[6]){ q, 0x102, ds }), -L_EINVAL);
    }
    for (unsigned cmd = 13; cmd <= 15; cmd += 2) {
        CHECK_EQ(lx_arch_syscall(c, mem, ctl, (uint64_t[6]){ idx, version | cmd, ds }), id);
        CHECK(lx_get_u32(ds + 20, &mode) && mode == (version ? 0600 : 0640));
        CHECK(lx_get_longs(ds + off, fields, 4) && fields[2] > 0);
        CHECK(lx_get_longs(ds + off + 4 * width + 8, &n, 1) && n == 1);
    }
    memset(mem + ds, 0xa5, 73);
    CHECK_EQ(lx_arch_syscall(c, mem, ctl, (uint64_t[6]){ 0, version | 3, ds }), idx);
    CHECK(lx_get_longs(ds + width, &n, 1) && n == 1);
    CHECK_EQ(mem[ds + width * 9], 0xa5);
    if (version) {
        memset(mem + ds, 0xa5, 21);
        CHECK_EQ(lx_arch_syscall(c, mem, ctl, (uint64_t[6]){ 0, 3, ds }), idx);
        uint32_t min_size;
        CHECK(lx_get_u32(ds + 4, &min_size) && min_size == 1);
        CHECK_EQ(mem[ds + 20], 0xa5);
    }
    CHECK_EQ(lx_arch_syscall(c, mem, ctl, (uint64_t[6]){ 0, version | 14, ds }), idx);
    uint32_t used;
    CHECK(lx_get_u32(ds, &used) && used == 1);
    CHECK(lx_get_longs(ds + width, &n, 1) && n == 1);
    CHECK_EQ(lx_arch_syscall(c, mem, ctl, (uint64_t[6]){ q }), 0);
    CHECK_EQ(mem[first + 17], 23);
    CHECK_EQ(lx_arch_syscall(c, mem, ctl, stat), 0);
    CHECK(lx_get_u32(ds + 20, &mode) && (mode & 01000));
    CHECK_EQ(lx_arch_syscall(c, mem, detach_nr, (uint64_t[6]){ (uint64_t)first }), 0);
    CHECK_EQ(lx_arch_syscall(c, mem, ctl, stat), -L_EINVAL);
    drop_dir();
}
#endif

#if defined(RL_MQ_MIPS)
static void aio_mask(bool time64)
{
    const mq_abi *abi = queue_abi();
    CHECK(abi != NULL);
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint8_t *mem = rl_mem_base();
    uint32_t setup = abi->open == 4271 ? 4241 : abi->open == 6234 ? 6200 : 5200;
    uint32_t wait = setup == 4241 ? 4368 : setup == 6200 ? 6332 : 5328;
    if (time64)
        wait = setup == 4241 ? 4416 : 6416;
    const uint64_t arg = NAME + 64, mask = NAME + 128, ts = NAME + 192, event = NAME + 256;
    CHECK_EQ(lx_arch_syscall(c, mem, setup, (uint64_t[6]){ 2, NAME }), 0);
    uint64_t ctx;
    CHECK(lx_get_ptr(NAME, &ctx) && ctx);
    uint64_t a[6] = { ctx, 0, 1, event, ts, arg };
    if (setup == 4241) {
        lx_arch_set_sp(c, lx_arch_sp(c) - 32);
        CHECK(lx_put_u32s(lx_arch_sp(c) + 16, (uint32_t[2]){ (uint32_t)ts, (uint32_t)arg }, 2));
    }
    CHECK(lx_put_ptr(arg, mask) && lx_put_ptr(arg + lx_arch_word, 8));
    CHECK_EQ(lx_arch_syscall(c, mem, wait, a), -L_EINVAL);
    CHECK(lx_put_ptr(arg, 8) && lx_put_ptr(arg + lx_arch_word, 16));
    CHECK_EQ(lx_arch_syscall(c, mem, wait, a), -L_EFAULT);
    CHECK(lx_put_ptr(arg, 0) && lx_put_ptr(arg + lx_arch_word, 0));
    CHECK_EQ(lx_arch_syscall(c, mem, wait, a), 0);
    CHECK(lx_put_ptr(arg, mask) && lx_put_ptr(arg + lx_arch_word, 16));
    CHECK(lx_put_bitmap(mask, (uint64_t[2]){ 1u << 15, 0 }, 16));
    if (time64 || lx_arch_word == 8)
        CHECK(lx_put_u64(ts + 8, 20000000));
    else
        CHECK(lx_put_u32(ts + 4, 20000000));
    uint64_t saved = (1ull << (L_SIGUSR1 - 1)) | (1ull << (L_SIGUSR2 - 1));
    lx_cur()->blocked = saved;
    lx_signal_post(L_SIGUSR1, 0, 1, 0);
    a[1] = 1;
    CHECK_EQ(lx_arch_syscall(c, mem, wait, a), 0);
    CHECK_EQ(lx_cur()->blocked, saved);
    CHECK(lx_signal_pending_set() & (1ull << (L_SIGUSR1 - 1)));
    CHECK_EQ(lx_arch_syscall(c, mem, setup + 1, (uint64_t[6]){ ctx }), 0);
    drop_dir();
}

TEST(mips_aio_mask_native_time) { aio_mask(false); }
TEST(mips_aio_mask_time64)
{
    if (lx_arch_word == 4)
        aio_mask(true);
}
#endif

#if defined(RL_MQ_MIPS) || defined(RL_MQ_PPC) || defined(RL_MQ_RISCV)
TEST(process_keyring_round_trip)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint8_t *mem = rl_mem_base();
    uint32_t add = 217;
#if defined(RL_MQ_MIPS)
    const mq_abi *abi = queue_abi();
    CHECK(abi != NULL);
    add = abi->open == 4271 ? 4280 : abi->open == 6234 ? 6243 : 5239;
    if (add == 4280) {
        lx_arch_set_sp(c, lx_arch_sp(c) - 32);
        CHECK(lx_put_u32(lx_arch_sp(c) + 16, (uint32_t)-2));
    }
#elif defined(RL_MQ_PPC)
    add = 269;
#endif
    memcpy(mem + NAME, "user", 5);
    memcpy(mem + ATTR, "relift.synthetic", sizeof "relift.synthetic");
    memcpy(mem + SEND, "\1\0\3\4", 4);
    uint64_t ring = (uint32_t)-2;
    uint64_t lookup[6] = { NAME, ATTR };
    int64_t id = lx_arch_syscall(c, mem, add, (uint64_t[6]){ NAME, ATTR, SEND, 4, ring });
    CHECK(id > 0 && id <= INT32_MAX);
    uint64_t serial = (uint64_t)id;
    if (add == 4280)
        CHECK(lx_put_u32(lx_arch_sp(c) + 16, 0));
    CHECK_EQ(lx_arch_syscall(c, mem, add + 1, lookup), id);
    CHECK_EQ(lx_arch_syscall(c, mem, add + 2, (uint64_t[6]){ 10, ring, NAME, ATTR }), id);
    uint64_t fetch[6] = { 11, serial, RECEIVE, 4 };
    mem[RECEIVE + 4] = 0xa5;
    CHECK_EQ(lx_arch_syscall(c, mem, add + 2, fetch), 4);
    CHECK_EQ(memcmp(mem + RECEIVE, mem + SEND, 4), 0);
    CHECK_EQ(mem[RECEIVE + 4], 0xa5);
    memcpy(mem + SEND, "abc", 3);
    CHECK_EQ(lx_arch_syscall(c, mem, add + 2, (uint64_t[6]){ 2, serial, SEND, 3 }), 0);
    CHECK_EQ(lx_arch_syscall(c, mem, add + 2, fetch), 3);
    CHECK_EQ(memcmp(mem + RECEIVE, "abc", 3), 0);
    CHECK_EQ(lx_arch_syscall(c, mem, add + 2, (uint64_t[6]){ 9, serial, ring }), 0);
    CHECK_EQ(lx_arch_syscall(c, mem, add + 1, lookup), -126);
#if defined(RL_MQ_MIPS)
    lx_arch_sys_restart(c, add + 1, lookup);
    CHECK_EQ(lx_syscall_entry(c, mem), RL_OK);
    CHECK_EQ(c->r[7], 1);
    CHECK_EQ(c->r[2], 161);
#endif
    drop_dir();
}
#endif

TEST(mq_wake_receiver_time64)
{
    if (lx_arch_word == 4)
        wake(false, true);
}
#endif

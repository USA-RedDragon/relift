/**
 * @file test_mq_wake.c
 * @brief Complete the only peer operation at the unlock preceding an unbounded queue wait.
 */
#if defined(__linux__)
#include "arch.h"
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
    uint64_t a[6] = { peer.fd, peer.buffer, 1 };
    peer.result = lx_arch_syscall(peer.ctx, rl_mem_base(), peer.nr, a);
}

static void wake(bool sending, bool time64)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint8_t *mem = rl_mem_base();
    strcpy((char *)mem + NAME, "wake");
    memset(mem + ATTR, 0, 64);
    mem[ATTR + lx_arch_word] = mem[ATTR + 2 * lx_arch_word] = 1;
    uint32_t open_nr = !strcmp(lx_arch_name, "arm") ? 274 : !strcmp(lx_arch_name, "i386") ? 277 : !strcmp(lx_arch_name, "x86_64") ? 240 : 180;
    uint32_t send = time64 ? 418 : open_nr + 2;
    int64_t fd = lx_arch_syscall(c, mem, open_nr, (uint64_t[6]){ NAME, L_O_CREAT | L_O_RDWR, 0600, ATTR });
    CHECK(fd >= 0);
    uint64_t put[6] = { (uint64_t)fd, SEND, 1 }, take[6] = { (uint64_t)fd, RECEIVE, 1 };
    mem[SEND] = 42;
    if (sending)
        CHECK_EQ(lx_arch_syscall(c, mem, send, put), 0);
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

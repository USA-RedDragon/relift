/**
 * @file test_proc.c
 * @brief The process, signal and key system calls of sys_*.c through
 * rl_svc as an aarch64 guest's `svc #0` reaches them. The expected values
 * are what the Linux kernel returns for the same sequence (checked with a
 * native program, as root in a user namespace for the privileged cases).
 */
#include "arm64.h"
#include "compat.h"
#include "gorder.h"
#include "hostcred.h"
#include "hostio.h"
#include "linux_priv.h"
#include "runner.h"
#include "sys_proc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const rl_linux_segment px_segments[] = {
    { 0x400000, L_PAGE, 0, L_PAGE, RL_LINUX_RX },
    { 0x401000, 2 * L_PAGE, L_PAGE, L_PAGE, RL_LINUX_RW },
};
static uint8_t px_image[2 * L_PAGE];
static const uint8_t px_image_id[32] = { 0 };
static const rl_linux_module px_modules[] = {
    {
        .name = "prog",
        .role = RL_LINUX_MAIN,
        .file = px_image,
        .file_size = sizeof px_image,
        .segments = px_segments,
        .segment_count = 2,
        .base = 0x400000,
        .span = 3 * L_PAGE,
        .entry = 0x400000,
        .phdr = 0x400040,
        .phent = 56,
        .phnum = 3,
    },
};
static rl_linux_program px_prog = {
    .name = "prog",
    .exec_path = "/bin/prog",
    .modules = px_modules,
    .module_count = 1,
    .code_lo = 0x400000,
    .code_hi = 0x403000,
    .stack_size = 0x800000,
    .image_id = px_image_id,
};
static char *px_args[] = { "prog" };

static rl_ctx *px_boot(void)
{
    memset(px_image, 0, sizeof px_image);
    rl_ctx *c = NULL;
    return lx_start(&px_prog, 1, px_args, &c) == 0 ? c : NULL;
}

static int64_t px_sys(rl_ctx *c, uint32_t nr, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    c->x[0] = a0;
    c->x[1] = a1;
    c->x[2] = a2;
    c->x[3] = a3;
    c->x[4] = c->x[5] = 0;
    c->x[8] = nr;
    int rc = rl_svc(c, rl_mem_base(), 0);
    return rc == RL_PENDING ? INT64_MIN : (int64_t)c->x[0];
}

enum { M = 0x401000 };
#define NOID 0xffffffffull
#define ALL ((2ull << 40) - 1)

static uint32_t px_rd32(uint64_t a)
{
    uint32_t v;
    memcpy(&v, rl_mem_base() + a, 4);
    return v;
}

static void ids(rl_ctx *c, uint32_t u[4], uint32_t g[3])
{
    px_sys(c, NR_getresuid, M, M + 4, M + 8, 0);
    u[0] = px_rd32(M), u[1] = px_rd32(M + 4), u[2] = px_rd32(M + 8);
    u[3] = lx_cred_cur()->fsuid;
    px_sys(c, NR_getresgid, M, M + 4, M + 8, 0);
    g[0] = px_rd32(M), g[1] = px_rd32(M + 4), g[2] = px_rd32(M + 8);
}

static int64_t capget(rl_ctx *c, uint32_t ver, uint32_t pid, uint64_t caps[3])
{
    uint32_t h[2] = { ver, pid };
    rl_vm_kernel_write(&lx.vm, M + 0x100, h, 8);
    memset(rl_mem_base() + M + 0x200, 0, 24);
    int64_t r = px_sys(c, NR_capget, M + 0x100, M + 0x200, 0, 0);
    uint32_t d[6];
    for (int i = 0; i < 6; i++)
        d[i] = px_rd32(M + 0x200 + 4 * (uint64_t)i);
    caps[0] = d[0] | (uint64_t)d[3] << 32;
    caps[1] = d[1] | (uint64_t)d[4] << 32;
    caps[2] = d[2] | (uint64_t)d[5] << 32;
    return r;
}

static int64_t capset(rl_ctx *c, uint64_t eff, uint64_t perm, uint64_t inh, uint32_t pid)
{
    uint32_t h[2] = { 0x20080522u, pid };
    uint32_t d[6] = { (uint32_t)eff, (uint32_t)perm, (uint32_t)inh, (uint32_t)(eff >> 32), (uint32_t)(perm >> 32), (uint32_t)(inh >> 32) };
    rl_vm_kernel_write(&lx.vm, M + 0x100, h, 8);
    rl_vm_kernel_write(&lx.vm, M + 0x200, d, 24);
    return px_sys(c, NR_capset, M + 0x100, M + 0x200, 0, 0);
}

#define IDS(c, a, b, cc, fs, d, e, f)                                                                                  \
    do {                                                                                                               \
        uint32_t u_[4], g_[3];                                                                                         \
        ids(c, u_, g_);                                                                                                \
        CHECK(u_[0] == (a) && u_[1] == (b) && u_[2] == (cc) && u_[3] == (fs) && g_[0] == (d) && g_[1] == (e) &&        \
              g_[2] == (f));                                                                                           \
    } while (0)

#define CAPS(c, eff, perm, inh)                                                                                        \
    do {                                                                                                               \
        uint64_t k_[3];                                                                                                \
        CHECK_EQ(capget(c, 0x20080522u, 0, k_), 0);                                                                    \
        CHECK_EQ(k_[0], (eff));                                                                                        \
        CHECK_EQ(k_[1], (perm));                                                                                       \
        CHECK_EQ(k_[2], (inh));                                                                                        \
    } while (0)

TEST(root_credentials_change_and_drop_capabilities_as_the_kernel_does)
{
    rl_ctx *c = px_boot();
    CHECK(c != NULL);
    lx_cred_seed((const uint32_t[3]){ 0, 0, 0 }, (const uint32_t[3]){ 0, 0, 0 }, (const uint32_t[1]){ 0 }, 1, true);
    IDS(c, 0, 0, 0, 0, 0, 0, 0);
    CAPS(c, ALL, ALL, 0);
    CHECK_EQ(px_sys(c, NR_setuid, NOID, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(px_sys(c, NR_setreuid, NOID, NOID, 0, 0), 0);
    CHECK_EQ(px_sys(c, NR_setgroups, 65537, M, 0, 0), -L_EINVAL);
    CHECK_EQ(px_sys(c, NR_setgroups, 1, 16, 0, 0), -L_EFAULT);
    lx_put_u32(M + 0x300, 5);
    lx_put_u32(M + 0x304, 3);
    CHECK_EQ(px_sys(c, NR_setgroups, 2, M + 0x300, 0, 0), 0);
    CHECK_EQ(px_sys(c, NR_getgroups, 0, 0, 0, 0), 2);
    CHECK_EQ(px_sys(c, NR_getgroups, 1, M + 0x300, 0, 0), -L_EINVAL);
    CHECK_EQ(px_sys(c, NR_getgroups, 2, M + 0x300, 0, 0), 2);
    CHECK(px_rd32(M + 0x300) == 3 && px_rd32(M + 0x304) == 5);
    CHECK_EQ(px_sys(c, NR_getgroups, NOID, M + 0x300, 0, 0), -L_EINVAL);
    CHECK_EQ(px_sys(c, NR_setresgid, 10, 11, 12, 0), 0);
    IDS(c, 0, 0, 0, 0, 10, 11, 12);
    CHECK_EQ(px_sys(c, NR_setregid, NOID, 13, 0, 0), 0);
    IDS(c, 0, 0, 0, 0, 10, 13, 13);
    CHECK_EQ(px_sys(c, NR_setgid, 14, 0, 0, 0), 0);
    IDS(c, 0, 0, 0, 0, 14, 14, 14);
    CHECK_EQ(px_sys(c, NR_setreuid, NOID, 20, 0, 0), 0);
    IDS(c, 0, 20, 20, 20, 14, 14, 14);
    CAPS(c, 0, ALL, 0);
    CHECK_EQ(px_sys(c, NR_setuid, 30, 0, 0, 0), -L_EPERM);
    CHECK_EQ(px_sys(c, NR_setuid, 0, 0, 0, 0), 0);
    IDS(c, 0, 0, 20, 0, 14, 14, 14);
    CAPS(c, ALL, ALL, 0);
    uint64_t no7 = ALL & ~(1ull << 7);
    CHECK_EQ(capset(c, 0, no7, 0, 0), 0);
    CAPS(c, 0, no7, 0);
    CHECK_EQ(capset(c, 1ull << 7, no7, 0, 0), -L_EPERM);
    CHECK_EQ(capset(c, 0, ALL, 0, 0), -L_EPERM);
    CHECK_EQ(capset(c, 0, no7, 1ull << 7, 0), -L_EPERM);
    CHECK_EQ(capset(c, 0, no7, 0, (uint32_t)hio_ppid()), -L_EPERM);
    uint64_t k[3];
    lx_put_u32(M + 0x100, 0x1234);
    CHECK_EQ(px_sys(c, NR_capset, M + 0x100, M + 0x200, 0, 0), -L_EINVAL);
    CHECK_EQ(px_rd32(M + 0x100), 0x20080522u);
    lx_put_u32(M + 0x100, 0x1234);
    CHECK_EQ(px_sys(c, NR_capget, M + 0x100, 0, 0, 0), 0);
    CHECK_EQ(px_rd32(M + 0x100), 0x20080522u);
    CHECK_EQ(capget(c, 0x1234, 0, k), -L_EINVAL);
    CHECK_EQ(capget(c, 0x20080522u, NOID, k), -L_EINVAL);
    CHECK_EQ(capget(c, 0x20080522u, 2000000000u, k), -L_ESRCH);
    memset(rl_mem_base() + M + 0x200, 0xee, 24);
    uint32_t h1[2] = { 0x19980330u, 0 };
    rl_vm_kernel_write(&lx.vm, M + 0x100, h1, 8);
    CHECK_EQ(px_sys(c, NR_capget, M + 0x100, M + 0x200, 0, 0), 0);
    CHECK(px_rd32(M + 0x200) == 0 && px_rd32(M + 0x204) == 0xffffff7fu && px_rd32(M + 0x208) == 0 &&
          px_rd32(M + 0x20c) == 0xeeeeeeeeu);
    CHECK_EQ(px_sys(c, NR_setuid, 40, 0, 0, 0), -L_EPERM);
    CHECK_EQ(capset(c, no7, no7, 0, 0), 0);
    CHECK_EQ(px_sys(c, NR_setresuid, 50, 50, 50, 0), -L_EPERM);
    CHECK_EQ(px_sys(c, NR_setuid, 20, 0, 0, 0), 0);
    IDS(c, 0, 20, 20, 20, 14, 14, 14);
    CAPS(c, 0, no7, 0);
    CHECK_EQ(px_sys(c, NR_setresuid, 20, 20, 20, 0), 0);
    IDS(c, 20, 20, 20, 20, 14, 14, 14);
    CAPS(c, 0, 0, 0);
    CHECK_EQ(px_sys(c, NR_setuid, 0, 0, 0, 0), -L_EPERM);
    CHECK_EQ(px_sys(c, NR_setgroups, 0, 0, 0, 0), -L_EPERM);
    CHECK_EQ(px_sys(c, NR_setgroups, 65537, M, 0, 0), -L_EPERM);
    CHECK_EQ(px_sys(c, NR_setgid, 14, 0, 0, 0), 0);
    CHECK_EQ(px_sys(c, NR_setgid, 10, 0, 0, 0), -L_EPERM);
    CHECK_EQ(px_sys(c, NR_setgid, 99, 0, 0, 0), -L_EPERM);
    IDS(c, 20, 20, 20, 20, 14, 14, 14);
    CHECK_EQ(px_sys(c, NR_getuid, 0, 0, 0, 0), 20);
    CHECK_EQ(px_sys(c, NR_geteuid, 0, 0, 0, 0), 20);
    CHECK_EQ(px_sys(c, NR_getgid, 0, 0, 0, 0), 14);
    CHECK_EQ(px_sys(c, NR_getegid, 0, 0, 0, 0), 14);
}

TEST(an_unprivileged_user_may_only_keep_its_own_ids)
{
    rl_ctx *c = px_boot();
    CHECK(c != NULL);
    lx_cred_seed((const uint32_t[3]){ 1000, 1000, 1000 }, (const uint32_t[3]){ 1000, 1000, 1000 }, (const uint32_t[1]){ 1000 }, 1,
                 false);
    CHECK_EQ(px_sys(c, NR_setuid, 1000, 0, 0, 0), 0);
    CHECK_EQ(px_sys(c, NR_setuid, 0, 0, 0, 0), -L_EPERM);
    CHECK_EQ(px_sys(c, NR_setresuid, NOID, NOID, NOID, 0), 0);
    CHECK_EQ(px_sys(c, NR_setresuid, 0, NOID, NOID, 0), -L_EPERM);
    CHECK_EQ(px_sys(c, NR_setreuid, 1000, 1000, 0, 0), 0);
    CHECK_EQ(px_sys(c, NR_setreuid, NOID, 0, 0, 0), -L_EPERM);
    CHECK_EQ(px_sys(c, NR_setgid, 1000, 0, 0, 0), 0);
    CHECK_EQ(px_sys(c, NR_setgid, 0, 0, 0, 0), -L_EPERM);
    CHECK_EQ(px_sys(c, NR_setregid, 0, NOID, 0, 0), -L_EPERM);
    CHECK_EQ(px_sys(c, NR_setresgid, NOID, NOID, 0, 0), -L_EPERM);
    CHECK_EQ(px_sys(c, NR_setgroups, 0, 0, 0, 0), -L_EPERM);
    CHECK_EQ(px_sys(c, NR_setgroups, 65537, 0, 0, 0), -L_EPERM);
    CHECK_EQ(capset(c, 1, 0, 0, 0), -L_EPERM);
    CHECK_EQ(capset(c, 0, 0, 0, 0), 0);
    CHECK_EQ(px_sys(c, NR_setuid, NOID, 0, 0, 0), -L_EINVAL);
    IDS(c, 1000, 1000, 1000, 1000, 1000, 1000, 1000);
    CHECK_EQ(px_sys(c, NR_getgroups, 0, 0, 0, 0), 1);
}

TEST(the_start_credentials_are_the_hosts_and_keeping_them_changes_nothing)
{
    rl_ctx *c = px_boot();
    CHECK(c != NULL);
    uint32_t hu[3], hg[3];
    hcred_ids(hu, hg);
    IDS(c, hu[0], hu[1], hu[2], hu[1], hg[0], hg[1], hg[2]);
    CHECK_EQ(px_sys(c, NR_setresuid, NOID, hu[1], NOID, 0), 0);
    CHECK_EQ(px_sys(c, NR_setresgid, NOID, hg[1], NOID, 0), 0);
    hcred_ids(hu, hg);
    IDS(c, hu[0], hu[1], hu[2], hu[1], hg[0], hg[1], hg[2]);
    CHECK(px_sys(c, NR_getgroups, 0, 0, 0, 0) >= 0);
    uint64_t k[3], h[3];
    CHECK_EQ(capget(c, 0x20080522u, 0, k), 0);
    if (hcred_caps(h))
        CHECK(k[0] == h[2] && k[1] == h[1] && k[2] == h[0]);
}

TEST(a_new_thread_takes_its_parents_credentials)
{
    rl_ctx *c = px_boot();
    CHECK(c != NULL);
    lx_cred_seed((const uint32_t[3]){ 0, 0, 0 }, (const uint32_t[3]){ 0, 0, 0 }, (const uint32_t[2]){ 0, 7 }, 2, true);
    CHECK_EQ(px_sys(c, NR_setresuid, 3, 4, 5, 0), 0);
    lx_thread t;
    memset(&t, 0, sizeof t);
    lx_px_clone(&t, lx_cur());
    CHECK(t.px.ready);
    CHECK(t.px.cred.uid == 3 && t.px.cred.euid == 4 && t.px.cred.suid == 5);
    CHECK_EQ(t.px.cred.groups, lx_cred_cur()->groups);
    int refs = lx_cred_cur()->groups->refs;
    CHECK(refs >= 2);
    lx_px_end(&t);
    CHECK_EQ(lx_cred_cur()->groups->refs, refs - 1);
}

static void host_ids(uint32_t u[3], uint32_t g[3], uint32_t *ng)
{
    hcred_ids(u, g);
    uint32_t list[64];
    *ng = hcred_groups(list, 64);
}

TEST(an_emulated_root_drops_to_nobody_while_the_host_keeps_relifts_own_ids)
{
    rl_ctx *c = px_boot();
    CHECK(c != NULL);
    uint32_t hu[3], hg[3], hn, au[3], ag[3], an;
    host_ids(hu, hg, &hn);
    lx_cred_seed((const uint32_t[3]){ 0, 0, 0 }, (const uint32_t[3]){ 0, 0, 0 }, (const uint32_t[1]){ 0 }, 1, true);
    CHECK_EQ(px_sys(c, NR_setgroups, 0, 0, 0, 0), 0);
    CHECK_EQ(px_sys(c, NR_setgid, 65534, 0, 0, 0), 0);
    CHECK_EQ(px_sys(c, NR_setuid, 65534, 0, 0, 0), 0);
    IDS(c, 65534, 65534, 65534, 65534, 65534, 65534, 65534);
    CAPS(c, 0, 0, 0);
    CHECK_EQ(px_sys(c, NR_getgroups, 0, 0, 0, 0), 0);
    host_ids(au, ag, &an);
    CHECK(memcmp(hu, au, sizeof hu) == 0 && memcmp(hg, ag, sizeof hg) == 0 && hn == an);
    CHECK_EQ(px_sys(c, NR_setuid, 0, 0, 0, 0), -L_EPERM);
}

TEST(the_runtime_keeps_its_file_access_whatever_ids_the_guest_takes_from_the_hosts_start)
{
    rl_ctx *c = px_boot();
    CHECK(c != NULL);
    uint32_t hu[3], hg[3], hn, au[3], ag[3], an;
    host_ids(hu, hg, &hn);
    uint64_t hc[3] = { 0, 0, 0 }, ac[3] = { 0, 0, 0 };
    bool caps = hcred_caps(hc);
    int64_t want = hu[1] == 0 ? 0 : -L_EPERM;
    CHECK_EQ(px_sys(c, NR_setgroups, 0, 0, 0, 0), want);
    CHECK_EQ(px_sys(c, NR_setresgid, 65534, 65534, 65534, 0), want);
    CHECK_EQ(px_sys(c, NR_setresuid, 65534, 65534, 65534, 0), want);
    CHECK_EQ(capset(c, 0, 0, 0, 0), 0);
    host_ids(au, ag, &an);
    CHECK(memcmp(hu, au, sizeof hu) == 0 && memcmp(hg, ag, sizeof hg) == 0 && hn == an);
    if (caps) {
        CHECK(hcred_caps(ac));
        CHECK(memcmp(hc, ac, sizeof hc) == 0);
    }
#if !defined(_WIN32)
    const char *dir = getenv("TMPDIR");
    char path[512];
    snprintf(path, sizeof path, "%s/relift-cred-%d", dir && *dir ? dir : ".", (int)hio_pid());
    int fd = hio_open(HIO_CWD, path, L_O_CREAT | L_O_RDWR | L_O_TRUNC, 0600);
    CHECK(fd >= 0);
    CHECK_EQ(hio_write(fd, "save", 4), 4);
    hio_close(fd);
    hio_unlink(HIO_CWD, path, false);
#endif
}

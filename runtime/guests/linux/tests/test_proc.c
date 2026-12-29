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
#include "hostfs2.h"
#include "hostio.h"
#include "hostsched.h"
#include "linux_priv.h"
#include "runner.h"
#include "sys_fs.h"
#include "sys_proc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(_WIN32)
#undef OUT
#endif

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

TEST(file_system_credentials_belong_to_the_guest_thread_not_the_host)
{
    rl_ctx *c = px_boot();
    CHECK(c != NULL);
    uint32_t hu[3], hg[3], hn, au[3], ag[3], an;
    host_ids(hu, hg, &hn);
    int64_t host_u = hio_fsid(false), host_g = hio_fsid(true);
    uint32_t u = host_u == 70001 ? 71001 : 70001, g = host_g == 80001 ? 81001 : 80001;
    lx_cred_seed((const uint32_t[3]){ u, u, u + 1 }, (const uint32_t[3]){ g, g, g + 1 }, NULL, 0, false);
    int64_t guest_u = px_sys(c, NR_setfsuid, NOID, 0, 0, 0);
    int64_t guest_g = px_sys(c, NR_setfsgid, NOID, 0, 0, 0);
    CHECK_EQ(hio_fsid(false), host_u);
    CHECK_EQ(hio_fsid(true), host_g);
    CHECK_EQ(guest_u, u);
    CHECK_EQ(guest_g, g);
    lx_thread *parent = lx_cur();
    lx_thread earlier = {0}, later = {0};
    lx_px_clone(&earlier, parent);
    CHECK_EQ(px_sys(c, NR_setfsuid, u + 1, 0, 0, 0), u);
    CHECK_EQ(px_sys(c, NR_setfsgid, g + 1, 0, 0, 0), g);
    CHECK_EQ(px_sys(c, NR_setfsuid, 0, 0, 0, 0), u + 1);
    CHECK_EQ(px_sys(c, NR_setfsgid, 0, 0, 0, 0), g + 1);
    lx_px_clone(&later, parent);
    CHECK_EQ(earlier.px.cred.fsuid, u);
    CHECK_EQ(earlier.px.cred.fsgid, g);
    CHECK_EQ(later.px.cred.fsuid, u + 1);
    CHECK_EQ(later.px.cred.fsgid, g + 1);
    CHECK_EQ(px_sys(c, NR_setfsuid, UINT64_MAX, 0, 0, 0), u + 1);
    CHECK_EQ(px_sys(c, NR_setfsgid, UINT64_MAX, 0, 0, 0), g + 1);
    lx_px_end(&earlier);
    lx_px_end(&later);
    lx_cred_seed((const uint32_t[3]){ 0 }, (const uint32_t[3]){ 0 }, NULL, 0, true);
    CHECK_EQ(px_sys(c, NR_setfsuid, u, 0, 0, 0), 0);
    CHECK_EQ(lx_cred_cur()->effective, lx_cap_all() & ~UINT64_C(0x10800021f));
    CHECK_EQ(px_sys(c, NR_setfsgid, g, 0, 0, 0), 0);
    CHECK_EQ(px_sys(c, NR_setfsuid, 0, 0, 0, 0), u);
    CHECK_EQ(lx_cred_cur()->effective, lx_cap_all());
    CHECK_EQ(px_sys(c, NR_setfsgid, 0, 0, 0, 0), g);
    CHECK_EQ(hio_fsid(false), host_u);
    CHECK_EQ(hio_fsid(true), host_g);
    host_ids(au, ag, &an);
    CHECK(memcmp(hu, au, sizeof hu) == 0 && memcmp(hg, ag, sizeof hg) == 0 && hn == an);
}

static void apply_thread_ids(rl_ctx *c)
{
    CHECK_EQ(px_sys(c, NR_setgid, 80003, 0, 0, 0), 0);
    CHECK_EQ(px_sys(c, NR_setuid, 70003, 0, 0, 0), 0);
    IDS(c, 70001, 70003, 70003, 70003, 80001, 80003, 80003);
    CHECK_EQ(px_sys(c, NR_setregid, 80003, 80001, 0, 0), 0);
    CHECK_EQ(px_sys(c, NR_setreuid, 70003, 70001, 0, 0), 0);
    IDS(c, 70003, 70001, 70001, 70001, 80003, 80001, 80001);
    CHECK_EQ(px_sys(c, NR_setresgid, UINT64_MAX, 80003, NOID, 0), 0);
    CHECK_EQ(px_sys(c, NR_setresuid, NOID, 70003, UINT64_MAX, 0), 0);
    IDS(c, 70003, 70003, 70001, 70003, 80003, 80003, 80001);
}

TEST(raw_credential_setters_change_only_the_calling_thread_until_repeated)
{
    rl_ctx *c = px_boot();
    CHECK(c != NULL);
    uint32_t hu[3], hg[3], hn, au[3], ag[3], an;
    host_ids(hu, hg, &hn);
    lx_cred_seed((const uint32_t[3]){ 70001, 70002, 70003 }, (const uint32_t[3]){ 80001, 80002, 80003 },
                 (const uint32_t[2]){ 17, 90001 }, 2, false);
    lx_thread *parent = lx_cur();
    lx_thread earlier = {0}, later = {0};
    lx_px_clone(&earlier, parent);
    apply_thread_ids(c);
    lx_px_clone(&later, parent);
    struct rl_thread *rt = rl_thread_current();
    earlier.rt = later.rt = rt;
    rt->guest = &earlier;
    IDS(c, 70001, 70002, 70003, 70002, 80001, 80002, 80003);
    apply_thread_ids(c);
    lx_thread *threads[] = { &later, &earlier, parent };
    for (unsigned i = 0; i < 3; ++i) {
        rt->guest = threads[i];
        IDS(c, 70003, 70003, 70001, 70003, 80003, 80003, 80001);
        CHECK_EQ(px_sys(c, NR_getgroups, 2, M, 0, 0), 2);
        CHECK_EQ(px_rd32(M), 17);
        CHECK_EQ(px_rd32(M + 4), 90001);
    }
    lx_px_end(&earlier);
    lx_px_end(&later);
    host_ids(au, ag, &an);
    CHECK(memcmp(hu, au, sizeof hu) == 0 && memcmp(hg, ag, sizeof hg) == 0 && hn == an);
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

static void sched_user(void)
{
    lx_cred_seed((const uint32_t[3]){ 1000, 1000, 1000 }, (const uint32_t[3]){ 1000, 1000, 1000 }, (const uint32_t[1]){ 1000 }, 1,
                 false);
    lx.rlim[13][0] = lx.rlim[13][1] = 30;
    lx.rlim[14][0] = lx.rlim[14][1] = 0;
}

static int64_t setsched(rl_ctx *c, int32_t pid, uint32_t policy, uint32_t prio, bool null)
{
    lx_put_u32(M + 0x500, prio);
    return px_sys(c, NR_sched_setscheduler, (uint64_t)(int64_t)pid, policy, null ? 0 : M + 0x500, 0);
}

static int64_t setattr(rl_ctx *c, uint32_t size, uint32_t policy, uint64_t flags, int32_t nice, uint32_t prio, uint32_t write)
{
    uint8_t b[128];
    memset(b, 0, sizeof b);
    uint32_t w[6] = { size, policy, (uint32_t)flags, (uint32_t)(flags >> 32), (uint32_t)nice, prio };
    memcpy(b, w, sizeof w);
    rl_vm_kernel_write(&lx.vm, M + 0x600, b, write ? write : sizeof b);
    return px_sys(c, NR_sched_setattr, 0, M + 0x600, 0, 0);
}

TEST(scheduling_calls_check_and_keep_policy_priority_and_nice_as_the_kernel_does)
{
    rl_ctx *c = px_boot();
    CHECK(c != NULL);
    sched_user();
    int64_t prio0 = px_sys(c, NR_getpriority, 0, 0, 0, 0);
    CHECK(prio0 >= 1 && prio0 <= 40);
    uint32_t nice0 = (uint32_t)(int32_t)(20 - prio0);
    static const int64_t maxes[9] = { -L_EINVAL, 0, 99, 99, 0, -L_EINVAL, 0, 0, 0 };
    static const int64_t mins[9] = { -L_EINVAL, 0, 1, 1, 0, -L_EINVAL, 0, 0, 0 };
    for (int p = -1; p <= 7; p++) {
        CHECK_EQ(px_sys(c, NR_sched_get_priority_max, (uint64_t)(int64_t)p, 0, 0, 0), maxes[p + 1]);
        CHECK_EQ(px_sys(c, NR_sched_get_priority_min, (uint64_t)(int64_t)p, 0, 0, 0), mins[p + 1]);
    }
    CHECK_EQ(px_sys(c, NR_sched_getscheduler, 0, 0, 0, 0), 0);
    CHECK_EQ(px_sys(c, NR_sched_getscheduler, (uint64_t)-1, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(px_sys(c, NR_sched_getscheduler, 2000000000u, 0, 0, 0), -L_ESRCH);
    CHECK_EQ(px_sys(c, NR_sched_getparam, 0, 0, 0, 0), -L_EINVAL);
    lx_put_u32(M + 0x500, 77);
    CHECK_EQ(px_sys(c, NR_sched_getparam, 0, M + 0x500, 0, 0), 0);
    CHECK_EQ(px_rd32(M + 0x500), 0);
    CHECK_EQ(setsched(c, 0, 0, 0, false), 0);
    CHECK_EQ(setsched(c, 0, 0, 1, false), -L_EINVAL);
    CHECK_EQ(setsched(c, 0, 1, 1, false), -L_EPERM);
    CHECK_EQ(setsched(c, 0, 1, 0, false), -L_EINVAL);
    CHECK_EQ(setsched(c, 0, 9, 0, false), -L_EINVAL);
    CHECK_EQ(setsched(c, 0, 0, 0, true), -L_EINVAL);
    CHECK_EQ(setsched(c, 0, 3, 0, false), 0);
    CHECK_EQ(px_sys(c, NR_sched_getscheduler, 0, 0, 0, 0), 3);
    CHECK_EQ(setsched(c, 0, 0x40000000, 0, false), 0);
    CHECK_EQ(px_sys(c, NR_sched_getscheduler, 0, 0, 0, 0), 0x40000000);
    lx_put_u32(M + 0x500, 0);
    CHECK_EQ(px_sys(c, NR_sched_setparam, 0, M + 0x500, 0, 0), 0);
    lx_put_u32(M + 0x500, 5);
    CHECK_EQ(px_sys(c, NR_sched_setparam, 0, M + 0x500, 0, 0), -L_EINVAL);
    int64_t ts[2] = { 9, 9 };
    rl_vm_kernel_write(&lx.vm, M + 0x540, ts, 16);
    CHECK_EQ(px_sys(c, NR_sched_rr_get_interval, 0, M + 0x540, 0, 0), 0);
    memcpy(ts, rl_mem_base() + M + 0x540, 16);
    CHECK(ts[0] == 0 && ts[1] > 0 && ts[1] < 1000000000);
    CHECK_EQ(px_sys(c, NR_sched_rr_get_interval, (uint64_t)-1, M + 0x540, 0, 0), -L_EINVAL);
    CHECK_EQ(px_sys(c, NR_sched_rr_get_interval, 2000000000u, M + 0x540, 0, 0), -L_ESRCH);
    memset(rl_mem_base() + M + 0x600, 0x55, 128);
    CHECK_EQ(px_sys(c, NR_sched_getattr, 0, M + 0x600, 48, 0), 0);
    CHECK(px_rd32(M + 0x600) == 48 && px_rd32(M + 0x604) == 0 && px_rd32(M + 0x608) == 1 && px_rd32(M + 0x610) == nice0 &&
          px_rd32(M + 0x614) == 0 && px_rd32(M + 0x630) == 0x55555555u);
    memset(rl_mem_base() + M + 0x600, 0x55, 128);
    CHECK_EQ(px_sys(c, NR_sched_getattr, 0, M + 0x600, 72, 0), 0);
    CHECK(px_rd32(M + 0x600) == 56 && px_rd32(M + 0x630) == 0 && px_rd32(M + 0x634) == 1024 && px_rd32(M + 0x638) == 0 &&
          px_rd32(M + 0x644) == 0 && px_rd32(M + 0x648) == 0x55555555u);
    CHECK_EQ(px_sys(c, NR_sched_getattr, 0, M + 0x600, 47, 0), -L_EINVAL);
    CHECK_EQ(px_sys(c, NR_sched_getattr, 0, M + 0x600, 48, 1), -L_EINVAL);
    CHECK_EQ(px_sys(c, NR_sched_getattr, 0, M + 0x600, 8192, 0), -L_EINVAL);
    CHECK_EQ(px_sys(c, NR_sched_getattr, 0, 0, 48, 0), -L_EINVAL);
    CHECK_EQ(px_sys(c, NR_sched_getattr, (uint64_t)-1, M + 0x600, 48, 0), -L_EINVAL);
    CHECK_EQ(setattr(c, 48, 0, 0, 3, 0, 0), -L_EPERM);
    CHECK_EQ(px_sys(c, NR_getpriority, 0, 0, 0, 0), prio0);
    CHECK_EQ(setattr(c, 40, 0, 0, 1, 0, 0), -L_E2BIG);
    CHECK_EQ(px_rd32(M + 0x600), 56);
    CHECK_EQ(setattr(c, 0, 0, 0, 4, 0, 0), -L_EPERM);
    CHECK_EQ(setattr(c, 64, 0, 0, 4, 0, 0), -L_EPERM);
    rl_mem_base()[M + 0x600 + 70] = 0;
    CHECK_EQ(setattr(c, 72, 0, 0, 4, 0, 0), -L_EPERM);
    uint8_t one = 1;
    lx_put(M + 0x600 + 70, &one, 1);
    CHECK_EQ(px_sys(c, NR_sched_setattr, 0, M + 0x600, 0, 0), -L_E2BIG);
    CHECK_EQ(px_rd32(M + 0x600), 56);
    CHECK_EQ(setattr(c, 48, 1, 0, 0, 1, 0), -L_EPERM);
    CHECK_EQ(setattr(c, 48, 6, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(setattr(c, 48, 9, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(setattr(c, 48, 0, 0x100, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(px_sys(c, NR_sched_setattr, 0, M + 0x600, 1, 0), -L_EINVAL);
    CHECK_EQ(px_sys(c, NR_sched_setattr, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(px_sys(c, NR_sched_setattr, (uint64_t)-1, M + 0x600, 0, 0), -L_EINVAL);
    CHECK_EQ(setattr(c, 48, 0, 1, 2, 0, 0), 0);
    CHECK_EQ(px_sys(c, NR_getpriority, 0, 0, 0, 0), 18);
}

TEST(nice_values_belong_to_each_thread_and_are_limited_by_rlimit_nice)
{
    rl_ctx *c = px_boot();
    CHECK(c != NULL);
    sched_user();
    CHECK_EQ(px_sys(c, NR_setpriority, 0, 0, 10, 0), 0);
    CHECK_EQ(px_sys(c, NR_getpriority, 0, 0, 0, 0), 10);
    CHECK_EQ(px_sys(c, NR_setpriority, 0, 0, 5, 0), 0);
    CHECK_EQ(px_sys(c, NR_setpriority, 0, 0, 40, 0), 0);
    CHECK_EQ(px_sys(c, NR_getpriority, 0, 0, 0, 0), 1);
    CHECK_EQ(px_sys(c, NR_setpriority, 0, (uint64_t)lx_cur()->tid, 19, 0), 0);
    CHECK_EQ(px_sys(c, NR_getpriority, 0, (uint64_t)lx_cur()->tid, 0, 0), 1);
    CHECK_EQ(px_sys(c, NR_getpriority, 0, 2000000000u, 0, 0), -L_ESRCH);
    CHECK_EQ(px_sys(c, NR_setpriority, 0, 2000000000u, 1, 0), -L_ESRCH);
    CHECK_EQ(px_sys(c, NR_getpriority, 3, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(px_sys(c, NR_setpriority, 0, (uint64_t)-1, 19, 0), -L_ESRCH);
    CHECK_EQ(px_sys(c, NR_setpriority, 0, 0, (uint64_t)-11, 0), -L_EACCES);
    CHECK_EQ(px_sys(c, NR_setpriority, 0, 0, (uint64_t)-10, 0), 0);
    CHECK_EQ(px_sys(c, NR_getpriority, 0, 0, 0, 0), 30);
    lx_thread other;
    memset(&other, 0, sizeof other);
    lx_px_clone(&other, lx_cur());
    other.tid = lx_cur()->tid + 77;
    CHECK_EQ(other.px.nice, -10);
    lx_mutex_lock(&lx_big);
    other.next = lx.threads;
    lx.threads = &other;
    lx_mutex_unlock(&lx_big);
    CHECK_EQ(px_sys(c, NR_setpriority, 0, (uint64_t)other.tid, 7, 0), 0);
    CHECK_EQ(px_sys(c, NR_getpriority, 0, (uint64_t)other.tid, 0, 0), 13);
    CHECK_EQ(px_sys(c, NR_getpriority, 0, 0, 0, 0), 30);
    CHECK(px_sys(c, NR_getpriority, 2, 0, 0, 0) >= 30);
    lx_mutex_lock(&lx_big);
    lx.threads = other.next;
    lx_mutex_unlock(&lx_big);
    lx_px_end(&other);
}

TEST(sched_setaffinity_places_the_thread_and_getaffinity_reads_it_back)
{
    rl_ctx *c = px_boot();
    CHECK(c != NULL);
    sched_user();
    uint64_t saved[16];
    memcpy(saved, lx_px_of(lx_cur())->affinity, sizeof saved);
    uint8_t m[128];
    memset(m, 0, sizeof m);
    rl_vm_kernel_write(&lx.vm, M + 0x700, m, sizeof m);
    unsigned n = hio_cpu_count();
    int64_t want = (int64_t)((n + 63) / 64 * 8);
    CHECK_EQ(px_sys(c, NR_sched_getaffinity, 0, (uint64_t)want, M + 0x700, 0), want);
    if (n > 32)
        CHECK_EQ(px_sys(c, NR_sched_getaffinity, 0, 4, M + 0x700, 0), -L_EINVAL);
    CHECK_EQ(px_sys(c, NR_sched_getaffinity, 0, 12, M + 0x700, 0), -L_EINVAL);
    CHECK_EQ(px_sys(c, NR_sched_getaffinity, 0, 128, M + 0x700, 0), want);
    m[0] = 1;
    rl_vm_kernel_write(&lx.vm, M + 0x700, m, 8);
    CHECK_EQ(px_sys(c, NR_sched_setaffinity, 0, 1, M + 0x700, 0), 0);
    memset(rl_mem_base() + M + 0x700, 0xff, 8);
    CHECK_EQ(px_sys(c, NR_sched_getaffinity, 0, 128, M + 0x700, 0), want);
    CHECK_EQ(rl_mem_base()[M + 0x700], 1);
    CHECK_EQ(rl_mem_base()[M + 0x701], 0);
    uint64_t host[16];
    hsched_affinity(hsched_self(), host);
#if defined(__linux__)
    CHECK_EQ(host[0], 1);
#endif
    uint32_t cpu = 99, node = 99;
    lx_put_u32(M + 0x780, 99);
    lx_put_u32(M + 0x784, 99);
    CHECK_EQ(px_sys(c, NR_getcpu, M + 0x780, M + 0x784, 0, 0), 0);
    cpu = px_rd32(M + 0x780);
    node = px_rd32(M + 0x784);
#if defined(__linux__)
    CHECK_EQ(cpu, 0);
#endif
    CHECK(cpu < n && node < 64);
    memset(m, 0, 8);
    rl_vm_kernel_write(&lx.vm, M + 0x700, m, 8);
    CHECK_EQ(px_sys(c, NR_sched_setaffinity, 0, 8, M + 0x700, 0), -L_EINVAL);
    if (n < 64) {
        uint64_t hi = 1ull << 63;
        rl_vm_kernel_write(&lx.vm, M + 0x700, &hi, 8);
        CHECK_EQ(px_sys(c, NR_sched_setaffinity, 0, 8, M + 0x700, 0), -L_EINVAL);
    }
    CHECK_EQ(px_sys(c, NR_sched_setaffinity, 2000000000u, 8, M + 0x700, 0), -L_ESRCH);
    CHECK_EQ(px_sys(c, NR_sched_setaffinity, 0, 8, 16, 0), -L_EFAULT);
    CHECK_EQ(px_sys(c, NR_getcpu, 0, 0, 0, 0), 0);
    CHECK_EQ(px_sys(c, NR_getcpu, 16, 0, 0, 0), -L_EFAULT);
    rl_vm_kernel_write(&lx.vm, M + 0x700, saved, sizeof saved);
    CHECK_EQ(px_sys(c, NR_sched_setaffinity, 0, 128, M + 0x700, 0), 0);
}

TEST(a_privileged_thread_takes_a_real_time_policy_and_reset_on_fork_drops_it_in_a_clone)
{
    rl_ctx *c = px_boot();
    CHECK(c != NULL);
    lx_cred_seed((const uint32_t[3]){ 0, 0, 0 }, (const uint32_t[3]){ 0, 0, 0 }, (const uint32_t[1]){ 0 }, 1, true);
    lx.rlim[14][0] = lx.rlim[14][1] = 0;
    CHECK_EQ(setsched(c, 0, 2 | 0x40000000, 10, false), 0);
    CHECK_EQ(px_sys(c, NR_sched_getscheduler, 0, 0, 0, 0), 2 | 0x40000000);
    CHECK_EQ(px_sys(c, NR_sched_getparam, 0, M + 0x500, 0, 0), 0);
    CHECK_EQ(px_rd32(M + 0x500), 10);
    int64_t ts[2];
    CHECK_EQ(px_sys(c, NR_sched_rr_get_interval, 0, M + 0x540, 0, 0), 0);
    memcpy(ts, rl_mem_base() + M + 0x540, 16);
    CHECK(ts[0] == 0 && ts[1] == 100000000);
    CHECK_EQ(px_sys(c, NR_sched_setattr, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(setattr(c, 48, 0, 0, -5, 0, 0), 0);
    CHECK_EQ(px_sys(c, NR_getpriority, 0, 0, 0, 0), 25);
    CHECK_EQ(setsched(c, 0, 1 | 0x40000000, 3, false), 0);
    lx_thread t;
    memset(&t, 0, sizeof t);
    lx_px_clone(&t, lx_cur());
    CHECK_EQ(t.px.policy, 0);
    CHECK_EQ(t.px.rt_prio, 0);
    CHECK_EQ(t.px.nice, 0);
    CHECK(!t.px.reset_on_fork);
    lx_px_end(&t);
    CHECK_EQ(px_sys(c, NR_sched_getscheduler, 0, 0, 0, 0), 1 | 0x40000000);
}

TEST(a_guest_root_never_raises_the_host_threads_priority_or_makes_it_real_time)
{
    rl_ctx *c = px_boot();
    CHECK(c != NULL);
    uint64_t h = hsched_self();
    int nice0 = hsched_nice(h), pol0, prio0;
    hsched_policy(h, &pol0, &prio0);
    lx_cred_seed((const uint32_t[3]){ 0, 0, 0 }, (const uint32_t[3]){ 0, 0, 0 }, (const uint32_t[1]){ 0 }, 1, true);
    lx_px_start(lx_cur());
    CHECK_EQ(setsched(c, 0, 1, 50, false), 0);
    CHECK_EQ(px_sys(c, NR_sched_getscheduler, 0, 0, 0, 0), 1);
    CHECK_EQ(px_sys(c, NR_setpriority, 0, 0, (uint64_t)-20, 0), 0);
    CHECK_EQ(px_sys(c, NR_getpriority, 0, 0, 0, 0), 40);
    int pol, prio;
    hsched_policy(h, &pol, &prio);
    CHECK_EQ(pol, pol0);
    CHECK_EQ(prio, prio0);
    CHECK_EQ(hsched_nice(h), nice0);
    CHECK_EQ(setsched(c, 0, 0, 0, false), 0);
    CHECK_EQ(px_sys(c, NR_setpriority, 0, 0, nice0 < 19 ? (uint64_t)(nice0 + 1) : 19, 0), 0);
#if defined(__linux__)
    CHECK_EQ(hsched_nice(h), nice0 < 19 ? nice0 + 1 : 19);
#endif
    CHECK_EQ(px_sys(c, NR_setuid, 65534, 0, 0, 0), 0);
    CHECK_EQ(px_sys(c, NR_setpriority, 0, (uint64_t)hio_ppid(), 19, 0), -L_EPERM);
    uint64_t one = 1;
    rl_vm_kernel_write(&lx.vm, M + 0x700, &one, 8);
    CHECK_EQ(px_sys(c, NR_sched_setaffinity, (uint64_t)hio_ppid(), 8, M + 0x700, 0), -L_EPERM);
    CHECK_EQ(px_sys(c, NR_setpriority, 1, 0, 19, 0), 0);
    CHECK_EQ(px_sys(c, NR_setpriority, 1, 2000000000u, 19, 0), -L_EPERM);
}

#if !defined(_WIN32)
static int64_t waitid_(rl_ctx *c, int which, int32_t id, uint64_t info, uint32_t opts, uint64_t ru)
{
    c->x[4] = ru;
    c->x[0] = (uint64_t)(int64_t)which;
    c->x[1] = (uint64_t)(int64_t)id;
    c->x[2] = info;
    c->x[3] = opts;
    c->x[5] = 0;
    c->x[8] = NR_waitid;
    int rc = rl_svc(c, rl_mem_base(), 0);
    return rc == RL_PENDING ? INT64_MIN : (int64_t)c->x[0];
}

static int32_t si32(uint64_t info, unsigned off) { return (int32_t)px_rd32(info + off); }

TEST(waitid_reports_exits_kills_stops_and_continues_with_the_kernels_siginfo)
{
    rl_ctx *c = px_boot();
    CHECK(c != NULL);
    const uint64_t I = M + 0x800, R = M + 0xa00;
    CHECK_EQ(waitid_(c, 0, 0, I, 4, 0), -L_ECHILD);
    CHECK_EQ(waitid_(c, 9, 0, I, 4, 0), -L_EINVAL);
    CHECK_EQ(waitid_(c, 0, 0, I, 0, 0), -L_EINVAL);
    CHECK_EQ(waitid_(c, 0, 0, I, 4 | 0x100, 0), -L_EINVAL);
    CHECK_EQ(waitid_(c, 1, -1, I, 4, 0), -L_EINVAL);
    CHECK_EQ(waitid_(c, 1, 0, I, 4, 0), -L_EINVAL);
    CHECK_EQ(waitid_(c, 2, -1, I, 4, 0), -L_EINVAL);
    CHECK_EQ(waitid_(c, 3, 99, I, 4, 0), -L_EBADF);
    int p[2];
    CHECK_EQ(hio_pipe(p), 0);
    int64_t pid = px_sys(c, NR_clone, L_SIGCHLD, 0, 0, 0);
    if (pid == 0) {
        char b;
        while (hio_read(p[0], &b, 1) == -L_EINTR) {
        }
        _Exit(7);
    }
    CHECK(pid > 0);
    memset(rl_mem_base() + I, 0x55, 128);
    CHECK_EQ(waitid_(c, 1, (int32_t)pid, I, 4 | 1, 0), 0);
    CHECK_EQ(si32(I, 0), 0);
    CHECK_EQ(si32(I, 16), 0);
    CHECK_EQ(si32(I, 32), 0x55555555);
    CHECK_EQ(hio_write(p[1], "x", 1), 1);
    memset(rl_mem_base() + I, 0, 128);
    CHECK_EQ(waitid_(c, 1, (int32_t)pid, I, 4 | 0x01000000, 0), 0);
    CHECK(si32(I, 0) == L_SIGCHLD && si32(I, 4) == 0 && si32(I, 8) == 1 && si32(I, 16) == (int32_t)pid && si32(I, 24) == 7);
    CHECK_EQ((uint32_t)si32(I, 20), hio_uid());
    memset(rl_mem_base() + I, 0, 128);
    memset(rl_mem_base() + R, 0x55, 144);
    CHECK_EQ(waitid_(c, 1, (int32_t)pid, I, 4, R), 0);
    CHECK(si32(I, 0) == L_SIGCHLD && si32(I, 8) == 1 && si32(I, 24) == 7);
    int64_t ru[18];
    memcpy(ru, rl_mem_base() + R, sizeof ru);
    CHECK(ru[1] >= 0 && ru[1] < 1000000 && ru[10] == 0);
#if defined(__linux__)
    CHECK(ru[4] > 0 && ru[8] > 0);
#endif
    CHECK_EQ(waitid_(c, 1, (int32_t)pid, I, 4, 0), -L_ECHILD);
    hio_close(p[0]);
    hio_close(p[1]);
    pid = px_sys(c, NR_clone, L_SIGCHLD, 0, 0, 0);
    if (pid == 0)
        hio_die_by_signal(L_SIGKILL);
    CHECK(pid > 0);
    CHECK_EQ(waitid_(c, 0, 0, I, 4, 0), 0);
    CHECK(si32(I, 8) == 2 && si32(I, 16) == (int32_t)pid && si32(I, 24) == L_SIGKILL);
    CHECK_EQ(hio_pipe(p), 0);
    pid = px_sys(c, NR_clone, L_SIGCHLD, 0, 0, 0);
    if (pid == 0) {
        hio_kill(hio_pid(), L_SIGSTOP);
        char b;
        while (hio_read(p[0], &b, 1) == -L_EINTR) {
        }
        _Exit(3);
    }
    CHECK(pid > 0);
    CHECK_EQ(waitid_(c, 1, (int32_t)pid, I, 2, 0), 0);
    CHECK(si32(I, 8) == 5 && si32(I, 24) == L_SIGSTOP);
    CHECK_EQ(hio_kill((int32_t)pid, L_SIGCONT), 0);
    CHECK_EQ(waitid_(c, 1, (int32_t)pid, I, 8, 0), 0);
    CHECK(si32(I, 8) == 6 && si32(I, 24) == L_SIGCONT);
    CHECK_EQ(hio_write(p[1], "x", 1), 1);
    hio_close(p[0]);
    hio_close(p[1]);
    CHECK_EQ(waitid_(c, 2, 0, I, 4, 0), 0);
    CHECK(si32(I, 8) == 1 && si32(I, 16) == (int32_t)pid && si32(I, 24) == 3);
    CHECK_EQ(waitid_(c, 0, 0, 0, 4, 0), -L_ECHILD);
    CHECK_EQ(waitid_(c, 0, 0, 16, 4, 0), -L_ECHILD);
    pid = px_sys(c, NR_clone, L_SIGCHLD, 0, 0, 0);
    if (pid == 0)
        _Exit(0);
    CHECK_EQ(waitid_(c, 0, 0, 16, 4, 0), -L_EFAULT);
    CHECK_EQ(waitid_(c, 0, 0, I, 4, 0), -L_ECHILD);
}
#endif

TEST(getrusage_fills_every_field_the_host_counts_and_checks_who)
{
    rl_ctx *c = px_boot();
    CHECK(c != NULL);
    const uint64_t R = M + 0xa00;
    int64_t ru[18];
    for (int who = -1; who <= 1; who++) {
        memset(rl_mem_base() + R, 0x55, 144);
        CHECK_EQ(px_sys(c, NR_getrusage, (uint64_t)(int64_t)who, R, 0, 0), 0);
        memcpy(ru, rl_mem_base() + R, sizeof ru);
        CHECK(ru[1] >= 0 && ru[1] < 1000000 && ru[3] >= 0 && ru[3] < 1000000);
        for (int i = 0; i < 18; i++)
            CHECK(ru[i] != 0x5555555555555555ll);
        if (who >= 0) {
            CHECK(ru[0] * 1000000 + ru[1] + ru[2] * 1000000 + ru[3] > 0);
#if defined(__linux__) || defined(__APPLE__) || defined(_WIN32)
            CHECK(ru[4] > 0);
#endif
        }
    }
    CHECK_EQ(px_sys(c, NR_getrusage, 2, R, 0, 0), -L_EINVAL);
    CHECK_EQ(px_sys(c, NR_getrusage, (uint64_t)-2, R, 0, 0), -L_EINVAL);
    CHECK_EQ(px_sys(c, NR_getrusage, 0, 16, 0, 0), -L_EFAULT);
}

TEST(personality_queries_sets_and_truncates_and_restart_syscall_is_eintr)
{
    rl_ctx *c = px_boot();
    CHECK(c != NULL);
    lx_personality_restore(0);
    CHECK_EQ(px_sys(c, NR_personality, 0xffffffffu, 0, 0, 0), 0);
    CHECK_EQ(px_sys(c, NR_personality, 0x0400000, 0, 0, 0), 0);
    CHECK_EQ(px_sys(c, NR_personality, 0xffffffffu, 0, 0, 0), 0x0400000);
    CHECK_EQ(px_sys(c, NR_personality, 8, 0, 0, 0), 0x0400000);
    CHECK_EQ(px_sys(c, NR_personality, 0x7fffffff, 0, 0, 0), 8);
    CHECK_EQ(px_sys(c, NR_personality, 0, 0, 0, 0), 0x7fffffff);
    CHECK_EQ(px_sys(c, NR_personality, 0x100000000ull, 0, 0, 0), 0);
    CHECK_EQ(px_sys(c, NR_personality, 0xffffffffu, 0, 0, 0), 0);
    CHECK_EQ(lx_personality(), 0);
    CHECK_EQ(px_sys(c, NR_restart_syscall, 0, 0, 0, 0), -L_EINTR);
}

static uint64_t rd_ptr(uint64_t a)
{
    uint64_t v;
    memcpy(&v, rl_mem_base() + a, 8);
    return v;
}

TEST(robust_list_registers_reads_back_and_marks_held_locks_owner_died_at_thread_end)
{
    rl_ctx *c = px_boot();
    CHECK(c != NULL);
    const uint64_t H = M + 0xc00, L1 = M + 0xc40, L2 = M + 0xc80, P = M + 0xcc0, OUT = M + 0xd00;
    CHECK_EQ(px_sys(c, NR_get_robust_list, 0, OUT, OUT + 8, 0), 0);
    CHECK_EQ(rd_ptr(OUT), 0);
    CHECK_EQ(rd_ptr(OUT + 8), 24);
    CHECK_EQ(px_sys(c, NR_set_robust_list, H, 23, 0, 0), -L_EINVAL);
    CHECK_EQ(px_sys(c, NR_set_robust_list, H, 24, 0, 0), 0);
    CHECK_EQ(px_sys(c, NR_get_robust_list, (uint64_t)lx_cur()->tid, OUT, OUT + 8, 0), 0);
    CHECK_EQ(rd_ptr(OUT), H);
    CHECK_EQ(px_sys(c, NR_get_robust_list, 2000000000u, OUT, OUT + 8, 0), -L_ESRCH);
    CHECK_EQ(px_sys(c, NR_get_robust_list, 0, OUT, 16, 0), -L_EFAULT);
    CHECK_EQ(px_sys(c, NR_get_robust_list, 0, 16, OUT + 8, 0), -L_EFAULT);
    CHECK_EQ(px_sys(c, NR_get_robust_list, (uint64_t)-1, OUT, OUT + 8, 0), -L_ESRCH);
    lx_thread t;
    memset(&t, 0, sizeof t);
    lx_px_clone(&t, lx_cur());
    t.tid = 4242;
    CHECK_EQ(t.px.robust_head, 0);
    t.px.robust_head = H;
    const int64_t off = 16;
    uint64_t head[3] = { L1, (uint64_t)off, P };
    uint64_t e1[1] = { L2 }, e2[1] = { H };
    memcpy(rl_mem_base() + H, head, 24);
    memcpy(rl_mem_base() + L1, e1, 8);
    memcpy(rl_mem_base() + L2, e2, 8);
    uint32_t w1 = 4242u | 0x80000000u, w2 = 1234, wp = 4242;
    memcpy(rl_mem_base() + L1 + off, &w1, 4);
    memcpy(rl_mem_base() + L2 + off, &w2, 4);
    memcpy(rl_mem_base() + P + off, &wp, 4);
    lx_px_end(&t);
    CHECK_EQ(px_rd32(L1 + off), 0xc0000000u);
    CHECK_EQ(px_rd32(L2 + off), 1234);
    CHECK_EQ(px_rd32(P + off), 0x40000000u);
    CHECK_EQ(t.px.robust_head, 0);
    uint64_t loop[1] = { L1 };
    memcpy(rl_mem_base() + L1, loop, 8);
    w1 = 4242;
    memcpy(rl_mem_base() + L1 + off, &w1, 4);
    head[2] = 0;
    memcpy(rl_mem_base() + H, head, 24);
    memset(&t, 0, sizeof t);
    lx_px_clone(&t, lx_cur());
    t.tid = 4242;
    t.px.robust_head = H;
    lx_px_end(&t);
    CHECK_EQ(px_rd32(L1 + off), 0x40000000u);
}

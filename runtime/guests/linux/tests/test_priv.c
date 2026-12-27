/**
 * @file test_priv.c
 * @brief The privileged calls through rl_svc as an aarch64 guest reaches
 * them, against what the Linux kernel returns as an ordinary user and as
 * the root of a user namespace with its own UTS namespace (oracle priv).
 */
#include "arm64.h"
#include "compat.h"
#include "gorder.h"
#include "hostio.h"
#include "linux_priv.h"
#include "runner.h"
#include "sys_proc.h"

#include <string.h>

static const rl_linux_segment pv_segments[] = {
    { 0x400000, L_PAGE, 0, L_PAGE, RL_LINUX_RX },
    { 0x401000, 2 * L_PAGE, L_PAGE, L_PAGE, RL_LINUX_RW },
};
static uint8_t pv_image[2 * L_PAGE];
static const uint8_t pv_image_id[32] = { 0 };
static const rl_linux_module pv_modules[] = {
    {
        .name = "prog",
        .role = RL_LINUX_MAIN,
        .file = pv_image,
        .file_size = sizeof pv_image,
        .segments = pv_segments,
        .segment_count = 2,
        .base = 0x400000,
        .span = 3 * L_PAGE,
        .entry = 0x400000,
        .phdr = 0x400040,
        .phent = 56,
        .phnum = 3,
    },
};
static rl_linux_program pv_prog = {
    .name = "prog",
    .exec_path = "/bin/prog",
    .modules = pv_modules,
    .module_count = 1,
    .code_lo = 0x400000,
    .code_hi = 0x403000,
    .stack_size = 0x800000,
    .image_id = pv_image_id,
};
static char *pv_args[] = { "prog" };

static rl_ctx *pv_boot(void)
{
    memset(pv_image, 0, sizeof pv_image);
    rl_ctx *c = NULL;
    return lx_start(&pv_prog, 1, pv_args, &c) == 0 ? c : NULL;
}

static int64_t pv_sys(rl_ctx *c, uint32_t nr, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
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

enum { PM = 0x401000, UTS = PM + 0x100, NAME = PM + 0x400 };

static void seed(bool root)
{
    uint32_t id = root ? 0 : 1000;
    lx_cred_seed((const uint32_t[3]){ id, id, id }, (const uint32_t[3]){ id, id, id }, (const uint32_t[1]){ id }, 1, root);
}

static const char *uts_field(int i) { return (const char *)rl_mem_base() + UTS + 65 * i; }

TEST(sethostname_and_setdomainname_need_cap_sys_admin_and_change_only_what_uname_reports)
{
    rl_ctx *c = pv_boot();
    CHECK(c != NULL);
    char host[65];
    hio_nodename(host, sizeof host);
    memset(rl_mem_base() + NAME, 'a', 80);
    memcpy(rl_mem_base() + NAME, "guestXYZ", 8);
    seed(false);
    CHECK_EQ(pv_sys(c, NR_sethostname, NAME, 5, 0, 0), -L_EPERM);
    CHECK_EQ(pv_sys(c, NR_sethostname, NAME, 65, 0, 0), -L_EPERM);
    CHECK_EQ(pv_sys(c, NR_setdomainname, NAME, 3, 0, 0), -L_EPERM);
    CHECK_EQ(pv_sys(c, NR_uname, UTS, 0, 0, 0), 0);
    CHECK(strcmp(uts_field(1), host) == 0 && strcmp(uts_field(5), "(none)") == 0);
    seed(true);
    CHECK_EQ(pv_sys(c, NR_sethostname, NAME, 65, 0, 0), -L_EINVAL);
    CHECK_EQ(pv_sys(c, NR_sethostname, NAME, (uint64_t)-1, 0, 0), -L_EINVAL);
    CHECK_EQ(pv_sys(c, NR_sethostname, 16, 4, 0, 0), -L_EFAULT);
    CHECK_EQ(pv_sys(c, NR_sethostname, NAME, 5, 0, 0), 0);
    CHECK_EQ(pv_sys(c, NR_uname, UTS, 0, 0, 0), 0);
    CHECK(strcmp(uts_field(1), "guest") == 0);
    char after[65];
    hio_nodename(after, sizeof after);
    CHECK(strcmp(after, host) == 0);
    CHECK_EQ(pv_sys(c, NR_sethostname, NAME, 0, 0, 0), 0);
    CHECK_EQ(pv_sys(c, NR_uname, UTS, 0, 0, 0), 0);
    CHECK_EQ(strlen(uts_field(1)), 0u);
    CHECK_EQ(pv_sys(c, NR_sethostname, NAME + 8, 64, 0, 0), 0);
    CHECK_EQ(pv_sys(c, NR_uname, UTS, 0, 0, 0), 0);
    CHECK_EQ(strlen(uts_field(1)), 64u);
    CHECK_EQ(pv_sys(c, NR_setdomainname, NAME, 65, 0, 0), -L_EINVAL);
    memcpy(rl_mem_base() + NAME, "dom", 3);
    CHECK_EQ(pv_sys(c, NR_setdomainname, NAME, 3, 0, 0), 0);
    CHECK_EQ(pv_sys(c, NR_uname, UTS, 0, 0, 0), 0);
    CHECK(strcmp(uts_field(5), "dom") == 0 && strcmp(uts_field(0), "Linux") == 0);
    seed(false);
}

TEST(calls_that_need_the_initial_namespace_return_eperm_even_for_a_guest_root)
{
    rl_ctx *c = pv_boot();
    CHECK(c != NULL);
    for (int r = 0; r < 2; r++) {
        seed(r == 1);
        CHECK_EQ(pv_sys(c, NR_vhangup, 0, 0, 0, 0), -L_EPERM);
        CHECK_EQ(pv_sys(c, NR_acct, 0, 0, 0, 0), -L_EPERM);
        CHECK_EQ(pv_sys(c, NR_reboot, 1, 2, 0, 0), -L_EPERM);
        CHECK_EQ(pv_sys(c, NR_reboot, 0xfee1dead, 672274793, 0, 0), -L_EPERM);
        CHECK_EQ(pv_sys(c, NR_syslog, 10, 0, 0, 0), -L_EPERM);
        CHECK_EQ(pv_sys(c, NR_syslog, 99, 0, 0, 0), -L_EPERM);
        CHECK_EQ(pv_sys(c, NR_init_module, NAME, 10, NAME, 0), -L_EPERM);
        CHECK_EQ(pv_sys(c, NR_finit_module, (uint64_t)-1, NAME, 0, 0), -L_EPERM);
        CHECK_EQ(pv_sys(c, NR_finit_module, 0, NAME, 0x80, 0), -L_EPERM);
        CHECK_EQ(pv_sys(c, NR_delete_module, NAME, 0, 0, 0), -L_EPERM);
        CHECK_EQ(pv_sys(c, NR_kexec_load, 0, 0, 0, 0), -L_EPERM);
        CHECK_EQ(pv_sys(c, NR_iopl, 3, 0, 0, 0), -L_EPERM);
        CHECK_EQ(pv_sys(c, NR_iopl, 0, 0, 0, 0), 0);
        CHECK_EQ(pv_sys(c, NR_iopl, 4, 0, 0, 0), -L_EINVAL);
        CHECK_EQ(pv_sys(c, NR_ioperm, 0x80, 1, 1, 0), -L_EPERM);
        CHECK_EQ(pv_sys(c, NR_ioperm, 0x80, 1, 0, 0), 0);
        CHECK_EQ(pv_sys(c, NR_ioperm, 65535, 2, 1, 0), -L_EINVAL);
    }
    seed(false);
}

TEST(landlock_reports_disabled_for_every_entrypoint)
{
    rl_ctx *c = pv_boot();
    CHECK(c != NULL);
    seed(false);
    CHECK_EQ(pv_sys(c, 444, 0, 0, 1, 0), -L_ENOTSUP);
    CHECK_EQ(pv_sys(c, 445, UINT32_MAX, 1, 0, 0), -L_ENOTSUP);
    CHECK_EQ(pv_sys(c, 446, UINT32_MAX, 0, 0, 0), -L_ENOTSUP);
    CHECK_EQ(pv_sys(c, 446, UINT32_MAX, 1, 0, 0), -L_ENOTSUP);
}

TEST(lsm_lists_only_the_guest_capability_module_and_does_not_fabricate_labels)
{
    rl_ctx *c = pv_boot();
    CHECK(c != NULL);
    uint32_t size;
    uint64_t module;
    CHECK(lx_put_u32(PM, 0));
    CHECK(lx_put_u64(UTS, UINT64_MAX));
    CHECK_EQ(pv_sys(c, 461, 0, PM, 0, 0), -L_E2BIG);
    CHECK(lx_get_u32(PM, &size));
    CHECK_EQ(size, 8);
    CHECK_EQ(pv_sys(c, 461, UTS, PM, 0, 0), 1);
    CHECK(lx_get_u64(UTS, &module));
    CHECK_EQ(module, 100);
    CHECK_EQ(pv_sys(c, 461, UTS, 0, 0, 0), -L_EFAULT);
    CHECK_EQ(pv_sys(c, 461, 0, PM, 0, 0), -L_EFAULT);
    CHECK_EQ(pv_sys(c, 461, UTS, PM, 1, 0), -L_EINVAL);
    CHECK_EQ(pv_sys(c, 459, 100, UTS, PM, 0), -L_ENOTSUP);
    CHECK_EQ(pv_sys(c, 459, 100, UTS, PM, 1), -L_ENOTSUP);
    CHECK(lx_get_u32(PM, &size));
    CHECK_EQ(size, 0);
    CHECK_EQ(pv_sys(c, 459, 0, UTS, PM, 0), -L_EINVAL);
    CHECK_EQ(pv_sys(c, 459, 100, 0, PM, 1), -L_EINVAL);
    CHECK(lx_put_u64(UTS + 8, 0));
    CHECK(lx_put_u64(UTS + 16, 32));
    CHECK(lx_put_u64(UTS + 24, 0));
    CHECK_EQ(pv_sys(c, 460, 100, UTS, 32, 0), -L_ENOTSUP);
    CHECK_EQ(pv_sys(c, 460, 100, UTS, 31, 0), -L_EINVAL);
    CHECK_EQ(pv_sys(c, 460, 100, 0, 32, 0), -L_EFAULT);
}

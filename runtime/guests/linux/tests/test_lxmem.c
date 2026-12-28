/**
 * @file test_lxmem.c
 * @brief The memory calls of sys_mem.c on aarch64, through rl_svc as a
 * guest's `svc #0` reaches them: page locks, residency, write-back, seals,
 * madvise's per-range advice, the one-node NUMA policy calls, membarrier,
 * protection keys, process_madvise and the file advice calls. The expected
 * results are the ones Linux 7.2 gives the same calls (oracle/mem.c of the
 * lane that added them).
 */
#include "arm64.h"
#include "hostio.h"
#include "linux_priv.h"
#include "lxmisc.h"
#include "runner.h"
#include "sys_fs.h"

#include <stdio.h>
#include <string.h>
#ifndef _WIN32
#include <unistd.h>
#endif

static const rl_linux_segment segments[] = {
    { 0x400000, L_PAGE, 0, L_PAGE, RL_LINUX_RX },
    { 0x401000, 2 * L_PAGE, L_PAGE, L_PAGE, RL_LINUX_RW },
};
static uint8_t image[2 * L_PAGE];
static const uint8_t image_id[32] = { 0 };
static const uint8_t conf_bytes[] = "alias a b\n";
static const char *const conf_paths[] = { "/lib/gconv/conf" };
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
    { .name = "data", .role = RL_LINUX_DATA, .paths = conf_paths, .path_count = 1, .file = conf_bytes, .file_size = sizeof conf_bytes - 1 },
};
static rl_linux_program prog = {
    .name = "prog",
    .exec_path = "/bin/prog",
    .modules = modules,
    .module_count = 2,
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

enum { P = L_PAGE, RW = L_PROT_READ | L_PROT_WRITE, ANON = L_MAP_PRIVATE | L_MAP_ANONYMOUS };

/** @brief A fresh anonymous mapping of pages pages with a free page on each side. */
static uint64_t fresh(rl_ctx *c, uint64_t pages, uint32_t prot)
{
    int64_t m = sys(c, NR_mmap, 0, (pages + 2) * P, L_PROT_NONE, ANON, ~0ull, 0);
    if (m <= 0)
        return 0;
    sys(c, NR_munmap, (uint64_t)m, P, 0, 0, 0, 0);
    sys(c, NR_munmap, (uint64_t)m + (pages + 1) * P, P, 0, 0, 0, 0);
    sys(c, NR_mprotect, (uint64_t)m + P, pages * P, prot, 0, 0, 0);
    return (uint64_t)m + P;
}

static uint8_t *at(uint64_t a) { return rl_mem_base() + a; }

#if defined(__linux__)
#include "mlock_refusal.h"

TEST(mlock_host_refusal_keeps_prior_locks_and_guest_quota)
{
    check_lock_refusal(boot(), 228, 229, 233);
}
#endif

TEST(mlock_family_counts_pages_against_rlimit_memlock_and_needs_every_page_mapped)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint64_t a = fresh(c, 8, RW);
    uint64_t hole = fresh(c, 1, RW);
    CHECK(a && hole);
    CHECK_EQ(sys(c, NR_mlock, a, 2 * P, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_mlock, a + 5, P, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_mlock, a, 32 * P, 0, 0, 0, 0), -L_ENOMEM);
    CHECK_EQ(sys(c, NR_mlock2, a, P, 2, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_mlock2, a + 2 * P, P, 1, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_mlock, hole, 2 * P, 0, 0, 0, 0), -L_ENOMEM);
    CHECK_EQ(sys(c, NR_mlock, hole + P, P, 0, 0, 0, 0), -L_ENOMEM);
    CHECK_EQ(sys(c, NR_munlock, hole, 2 * P, 0, 0, 0, 0), -L_ENOMEM);
    CHECK_EQ(sys(c, NR_munlock, a, 4 * P, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_mlockall, 0, 0, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_mlockall, 4, 0, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_mlockall, 8, 0, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_mlockall, 1, 0, 0, 0, 0, 0), -L_ENOMEM);
    CHECK_EQ(sys(c, NR_mlockall, 2, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_munlockall, 0, 0, 0, 0, 0, 0), 0);
    lx.rlim[L_RLIMIT_MEMLOCK][0] = 0;
    CHECK_EQ(sys(c, NR_mlock, a, P, 0, 0, 0, 0), -L_EPERM);
    CHECK_EQ(sys(c, NR_mlockall, 2, 0, 0, 0, 0, 0), -L_EPERM);
}

TEST(msync_and_mincore_check_flags_alignment_and_holes)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint64_t a = fresh(c, 4, RW);
    uint64_t hole = fresh(c, 1, RW);
    CHECK(a && hole);
    CHECK_EQ(sys(c, NR_msync, a, P, 8, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_msync, a + 1, P, 4, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_msync, a, P, 5, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_msync, a, 0, 4, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_msync, a, P, 4, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_msync, hole, 2 * P, 4, 0, 0, 0), -L_ENOMEM);
    CHECK_EQ(sys(c, NR_msync, hole + P, 2 * P, 1, 0, 0, 0), -L_ENOMEM);
    CHECK_EQ(sys(c, NR_mlock, a, P, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_msync, a, P, 2, 0, 0, 0), -L_EBUSY);
    CHECK_EQ(sys(c, NR_munlock, a, P, 0, 0, 0, 0), 0);
    uint64_t vec = 0x401000;
    CHECK_EQ(sys(c, NR_mincore, a + 1, P, vec, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_mincore, hole, 2 * P, vec, 0, 0, 0), -L_ENOMEM);
    CHECK_EQ(sys(c, NR_mincore, a, P, 8, 0, 0, 0), -L_EFAULT);
    memset(at(vec), 9, 4);
    at(a)[0] = 1;
    at(a + P)[0] = 1;
    CHECK_EQ(sys(c, NR_mincore, a, 3 * P - 1, vec, 0, 0, 0), 0);
    CHECK_EQ(at(vec)[0], 1);
    CHECK_EQ(at(vec)[1], 1);
    CHECK(at(vec)[2] <= 1);
    CHECK_EQ(at(vec)[3], 9);
}

TEST(madvise_reloads_private_file_pages_after_the_mapping_fd_closes)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    T_SCOPED_DIR(d);
    CHECK(t_scoped_dir_make(&d, "relift-madvise-XXXXXX"));
    char path[sizeof d.path + 16];
    snprintf(path, sizeof path, "%s/data", d.path);
    int64_t h = hio_open(HIO_CWD, path, L_O_RDWR | L_O_CREAT | L_O_EXCL, 0600);
    CHECK(h >= 0);
    CHECK_EQ(hio_ftruncate((int)h, 3 * P), 0);
    CHECK_EQ(hio_pwrite((int)h, "s", 1, P), 1);
    CHECK_EQ(hio_pwrite((int)h, "t", 1, 2 * P), 1);
    int64_t fd = lx_fd_install((int)h, false);
    CHECK(fd >= 0);
    int64_t a = sys(c, NR_mmap, 0, 2 * P, RW, 2, fd, P);
    CHECK(a > 0);
    CHECK_EQ(sys(c, NR_close, fd, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(at(a)[0], 's');
    CHECK_EQ(at(a + P)[0], 't');
    at(a)[0] = 'A';
    at(a + P)[0] = 'B';
    CHECK_EQ(sys(c, NR_mprotect, a + P, P, L_PROT_READ, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_madvise, a + P, P, 4, 0, 0, 0), 0);
    CHECK_EQ(at(a)[0], 'A');
    CHECK_EQ(at(a + P)[0], 't');
    CHECK_EQ(sys(c, NR_madvise, a, P, 4, 0, 0, 0), 0);
    CHECK_EQ(at(a)[0], 's');
    CHECK_EQ(sys(c, NR_munmap, a, 2 * P, 0, 0, 0, 0), 0);
}

TEST(madvise_takes_the_kernels_advice_values_and_refuses_what_a_range_cannot_take)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint64_t a = fresh(c, 4, RW);
    uint64_t ro = fresh(c, 2, L_PROT_READ);
    uint64_t none = fresh(c, 2, L_PROT_NONE);
    uint64_t hole = fresh(c, 1, RW);
    CHECK(a && ro && none && hole);
    CHECK_EQ(sys(c, NR_madvise, a, P, 5, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_madvise, a, P, 100, 0, 0, 0), -L_EPERM);
    CHECK_EQ(sys(c, NR_madvise, a, P, 28, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_madvise, ro, P, 23, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_madvise, none, P, 22, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_madvise, ro, P, 22, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_madvise, hole, 2 * P, 4, 0, 0, 0), -L_ENOMEM);
    CHECK_EQ(sys(c, NR_mlock, a, P, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_madvise, a, P, 4, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_madvise, a, P, 24, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_madvise, a, P, 102, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_madvise, a, P, 20, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_madvise, a, P, 8, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_munlock, a, P, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_madvise, a, P, 9, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_madvise, a, P, 18, 0, 0, 0), 0);
    at(a)[0] = 7;
    CHECK_EQ(sys(c, NR_madvise, a, P, 4, 0, 0, 0), 0);
    CHECK_EQ(at(a)[0], 0);
}

TEST(guard_pages_fault_until_removed_and_survive_mprotect)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint64_t g = fresh(c, 3, RW);
    CHECK(g);
    at(g + P)[0] = 3;
    CHECK_EQ(sys(c, NR_madvise, g + P, P, 102, 0, 0, 0), 0);
    CHECK(!lx_ok(g + P, 1, RL_VM_R));
    CHECK(lx_ok(g, 1, RL_VM_W));
    CHECK_EQ(sys(c, NR_madvise, g + P, P, 102, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_mprotect, g, 3 * P, L_PROT_READ, 0, 0, 0), 0);
    CHECK(!lx_ok(g + P, 1, RL_VM_R));
    CHECK(lx_ok(g + 2 * P, 1, RL_VM_R));
    CHECK_EQ(sys(c, NR_madvise, g + P, P, 103, 0, 0, 0), 0);
    CHECK(lx_ok(g + P, 1, RL_VM_R));
    CHECK(!lx_ok(g + P, 1, RL_VM_W));
    CHECK_EQ(at(g + P)[0], 0);
    CHECK_EQ(sys(c, NR_madvise, g, P, 103, 0, 0, 0), 0);
}

TEST(mseal_stops_unmap_protect_remap_and_fixed_maps_and_discard_of_read_only_memory)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint64_t a = fresh(c, 4, RW);
    uint64_t ro = fresh(c, 2, L_PROT_READ);
    uint64_t hole = fresh(c, 1, RW);
    CHECK(a && ro && hole);
    CHECK_EQ(sys(c, NR_mseal, a, P, 1, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_mseal, a + 1, P, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_mseal, hole, 2 * P, 0, 0, 0, 0), -L_ENOMEM);
    CHECK_EQ(sys(c, NR_mseal, a, ~0ull, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_mseal, a, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_mseal, a + 3 * P, P, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_mseal, a + 3 * P, P, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_mprotect, a + 3 * P, P, L_PROT_READ, 0, 0, 0), -L_EPERM);
    CHECK_EQ(sys(c, NR_munmap, a + 2 * P, 2 * P, 0, 0, 0, 0), -L_EPERM);
    CHECK(lx_ok(a + 2 * P, 1, RL_VM_W));
    CHECK_EQ(sys(c, NR_mremap, a + 3 * P, P, 2 * P, 1, 0, 0), -L_EPERM);
    CHECK_EQ(sys(c, NR_madvise, a + 3 * P, P, 4, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_mmap, a + 3 * P, P, L_PROT_READ, ANON | L_MAP_FIXED, ~0ull, 0), -L_EPERM);
    CHECK_EQ(sys(c, NR_mseal, ro, P, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_madvise, ro, P, 4, 0, 0, 0), -L_EPERM);
    CHECK_EQ(sys(c, NR_madvise, ro, P, 3, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_munmap, a, 2 * P, 0, 0, 0, 0), 0);
}

TEST(mseal_checks_anonymous_discard_per_vma)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    const uint64_t a = fresh(c, 2, RW);
    CHECK(a);
    CHECK_EQ(sys(c, NR_mmap, a, P, RW, L_MAP_SHARED | L_MAP_ANONYMOUS | L_MAP_FIXED, ~0ull, 0), (int64_t)a);
    at(a + P)[0] = 42;
    CHECK_EQ(sys(c, NR_mprotect, a, 2 * P, L_PROT_READ, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_mseal, a + P, P, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_madvise, a, 2 * P, 4, 0, 0, 0), -L_EPERM);
    CHECK_EQ(at(a + P)[0], 42);
}

TEST(mseal_stops_mprotect_at_the_seal_before_a_later_hole)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    const uint64_t a = fresh(c, 2, RW);
    CHECK(a);
    CHECK_EQ(sys(c, NR_mseal, a + P, P, 0, 0, 0, 0), 0);
    CHECK(!lx_mapped(a + 2 * P, P));
    CHECK_EQ(sys(c, NR_mprotect, a, 3 * P, L_PROT_READ, 0, 0, 0), -L_EPERM);
    CHECK(!lx_ok(a, 1, RL_VM_W));
    CHECK(lx_ok(a + P, 1, RL_VM_W));
}

TEST(mseal_madvise_keeps_the_effect_before_an_intermediate_locked_vma)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    const uint64_t a = fresh(c, 3, RW);
    CHECK(a);
    at(a)[0] = at(a + P)[0] = at(a + 2 * P)[0] = 42;
    CHECK_EQ(sys(c, NR_mprotect, a, 3 * P, L_PROT_READ, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_mlock, a + P, P, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_mseal, a + 2 * P, P, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_madvise, a, 3 * P, 4, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(at(a)[0], 0);
    CHECK_EQ(at(a + P)[0], 42);
    CHECK_EQ(at(a + 2 * P)[0], 42);
}

TEST(mremap_moves_to_a_fixed_address_and_keeps_the_old_range_with_dontunmap)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint64_t a = fresh(c, 8, RW);
    CHECK(a);
    CHECK_EQ(sys(c, NR_mremap, a, P, 2 * P, 1 | 4, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_mremap, a, P, P, 4, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_mremap, a, P, P, 2, a + 6 * P, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_mremap, a, 2 * P, 2 * P, 3, a + P, 0), -L_EINVAL);
    at(a + 4 * P)[0] = 5;
    CHECK_EQ(sys(c, NR_mlock, a + 4 * P, P, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_mremap, a + 4 * P, P, P, 3, a + 6 * P, 0), (int64_t)(a + 6 * P));
    CHECK_EQ(at(a + 6 * P)[0], 5);
    CHECK(!lx_ok(a + 4 * P, 1, RL_VM_R));
    CHECK_EQ(sys(c, NR_msync, a + 6 * P, P, 2, 0, 0, 0), -L_EBUSY);
    int64_t r = sys(c, NR_mremap, a + 6 * P, P, P, 1 | 4, 0, 0);
    CHECK(r > 0 && (uint64_t)r != a + 6 * P);
    CHECK_EQ(at((uint64_t)r)[0], 5);
    CHECK(lx_ok(a + 6 * P, 1, RL_VM_W));
    CHECK_EQ(at(a + 6 * P)[0], 0);
    CHECK_EQ(sys(c, NR_msync, a + 6 * P, P, 2, 0, 0, 0), 0);
}

TEST(membarrier_follows_registration_and_query_lists_the_commands)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    int64_t q = sys(c, NR_membarrier, 0, 0, 0, 0, 0, 0);
    CHECK(q > 0);
    CHECK_EQ(q & 0x3fe, 0x27e);
    CHECK_EQ(sys(c, NR_membarrier, 0, 1, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_membarrier, 8, 0, 0, 0, 0, 0), -L_EPERM);
    CHECK_EQ(sys(c, NR_membarrier, 16, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_membarrier, 8, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_membarrier, 32, 0, 0, 0, 0, 0), -L_EPERM);
    CHECK_EQ(sys(c, NR_membarrier, 2, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_membarrier, 4, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_membarrier, 512, 0, 0, 0, 0, 0), 20);
    CHECK_EQ(sys(c, NR_membarrier, 3, 0, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_membarrier, 128, 2, 0, 0, 0, 0), -L_EINVAL);
}

TEST(numa_calls_see_one_node)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint64_t a = fresh(c, 4, RW);
    uint64_t hole = fresh(c, 1, RW);
    CHECK(a && hole);
    const uint64_t m = 0x401000, mode = 0x401100, out = 0x401200;
    uint64_t nm = 1;
    memcpy(at(m), &nm, 8);
    memset(at(out), 9, 16);
    CHECK_EQ(sys(c, NR_get_mempolicy, mode, out, 128, 0, 0, 0), 0);
    CHECK_EQ(*(int32_t *)at(mode), 0);
    CHECK_EQ(*(uint64_t *)at(out), 0);
    CHECK_EQ(*(uint64_t *)at(out + 8), 0);
    CHECK_EQ(sys(c, NR_set_mempolicy, 2, m, 64, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_get_mempolicy, mode, out, 128, 0, 0, 0), 0);
    CHECK_EQ(*(int32_t *)at(mode), 2);
    CHECK_EQ(*(uint64_t *)at(out), 1);
    nm = 2;
    memcpy(at(m), &nm, 8);
    CHECK_EQ(sys(c, NR_set_mempolicy, 2, m, 64, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_set_mempolicy, 2 | (1 << 15), m, 64, 0, 0, 0), -L_EINVAL);
    nm = 0;
    memcpy(at(m), &nm, 8);
    CHECK_EQ(sys(c, NR_set_mempolicy, 2, m, 64, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_set_mempolicy, 1, m, 64, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_get_mempolicy, mode, out, 128, 0, 0, 0), 0);
    CHECK_EQ(*(int32_t *)at(mode), 4);
    CHECK_EQ(sys(c, NR_set_mempolicy, 7, m, 64, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_set_mempolicy, 2 | (3 << 14), m, 64, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_set_mempolicy, 3 | (1 << 13), m, 64, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_set_mempolicy, 0, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_get_mempolicy, mode, out, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_get_mempolicy, mode, 0, 0, a, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_get_mempolicy, mode, 0, 0, 0, 1, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_get_mempolicy, 0, out, 128, 0, 4, 0), 0);
    CHECK_EQ(*(uint64_t *)at(out), 1);
    CHECK_EQ(sys(c, NR_get_mempolicy, mode, 0, 0, hole + P, 2, 0), -L_EFAULT);
    at(a)[0] = 1;
    CHECK_EQ(sys(c, NR_get_mempolicy, mode, 0, 0, a, 3, 0), 0);
    CHECK_EQ(*(int32_t *)at(mode), 0);
    nm = 1;
    memcpy(at(m), &nm, 8);
    CHECK_EQ(sys(c, NR_mbind, a, 2 * P, 3, m, 64, 0), 0);
    CHECK_EQ(sys(c, NR_get_mempolicy, mode, out, 128, a + P, 2, 0), 0);
    CHECK_EQ(*(int32_t *)at(mode), 3);
    CHECK_EQ(*(uint64_t *)at(out), 1);
    CHECK_EQ(sys(c, NR_mbind, hole, 2 * P, 2, m, 64, 0), -L_EFAULT);
    CHECK_EQ(sys(c, NR_mbind, a, P, 2, m, 64, 4), -L_EPERM);
    CHECK_EQ(sys(c, NR_mbind, a, P, 2, m, 64, 8), -L_EINVAL);
    CHECK_EQ(sys(c, NR_set_mempolicy_home_node, a, P, 0, 0, 0, 0), -L_ENOTSUP);
    CHECK_EQ(sys(c, NR_mbind, a, P, 2, m, 64, 0), 0);
    CHECK_EQ(sys(c, NR_set_mempolicy_home_node, a, P, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_set_mempolicy_home_node, a, P, 1, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_set_mempolicy_home_node, a + 3 * P, P, 0, 0, 0, 0), -L_ENOENT);
    CHECK_EQ(sys(c, NR_migrate_pages, 0, 64, m, m, 0, 0), 0);
    nm = 2;
    memcpy(at(m), &nm, 8);
    CHECK_EQ(sys(c, NR_migrate_pages, 0, 64, m, m, 0, 0), -L_EPERM);
    const uint64_t pages = 0x401300, nodes = 0x401400, st = 0x401500;
    uint64_t pv[3] = { a + 2 * P, hole + P, a + 3 * P };
    memcpy(at(pages), pv, sizeof pv);
    memset(at(nodes), 0, 12);
    CHECK_EQ(sys(c, NR_move_pages, 0, 3, pages, 0, st, 0), 0);
    CHECK_EQ(*(int32_t *)at(st + 4), -L_EFAULT);
    CHECK_EQ(sys(c, NR_move_pages, 0, 3, pages, nodes, st, 2), 0);
    *(int32_t *)at(nodes) = 1;
    CHECK_EQ(sys(c, NR_move_pages, 0, 3, pages, nodes, st, 2), -L_ENODEV);
    CHECK_EQ(sys(c, NR_move_pages, 0, 1, pages, 0, st, 8), -L_EINVAL);
}

TEST(protection_keys_shadow_stacks_and_process_madvise_answer_as_on_a_cpu_without_them)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint64_t a = fresh(c, 2, RW);
    CHECK(a);
    CHECK_EQ(sys(c, NR_pkey_alloc, 1, 0, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_pkey_alloc, 0, 4, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_pkey_alloc, 0, 0, 0, 0, 0, 0), -L_ENOSPC);
    CHECK_EQ(sys(c, NR_pkey_free, 0, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_pkey_free, 0, 0, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_pkey_mprotect, a, P, L_PROT_READ, 9, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_pkey_mprotect, a, P, L_PROT_READ | 0x03000000, 9, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_pkey_mprotect, a, 0, L_PROT_READ, 9, 0, 0), 0);
    CHECK_EQ(sys(c, NR_pkey_mprotect, a, P, L_PROT_READ, ~0ull, 0, 0), 0);
    CHECK(!lx_ok(a, 1, RL_VM_W));
    CHECK_EQ(sys(c, NR_map_shadow_stack, 0, P, 4, 0, 0, 0), -L_ENOTSUP);
    const uint64_t iov = 0x401000;
    uint64_t v[2] = { a + P, P };
    memcpy(at(iov), v, sizeof v);
    CHECK_EQ(sys(c, NR_process_madvise, (uint64_t)-10000, iov, 1, 3, 1, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_process_madvise, (uint64_t)-10000, iov, 1, 3, 0, 0), (int64_t)P);
    CHECK_EQ(sys(c, NR_process_madvise, (uint64_t)-10001, iov, 1, 4, 0, 0), (int64_t)P);
    CHECK_EQ(sys(c, NR_process_madvise, 999, iov, 1, 3, 0, 0), -L_EBADF);
    CHECK_EQ(sys(c, NR_process_madvise, (uint64_t)-10000, iov, 1025, 3, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_process_mrelease, (uint64_t)-10000, 0, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_process_mrelease, (uint64_t)-10000, 1, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_process_mrelease, 999, 0, 0, 0, 0, 0), -L_EBADF);
}

TEST(file_advice_checks_the_descriptor_kind_and_cachestat_counts_cached_pages)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    const uint64_t m = 0x401000;
    CHECK_EQ(sys(c, NR_pipe2, m, 0, 0, 0, 0, 0), 0);
    int32_t pp[2];
    memcpy(pp, at(m), 8);
    CHECK_EQ(sys(c, NR_fadvise64, (uint64_t)pp[0], 0, 0, 3, 0, 0), -L_ESPIPE);
    CHECK_EQ(sys(c, NR_fadvise64, 999, 0, 0, 3, 0, 0), -L_EBADF);
    CHECK_EQ(sys(c, NR_readahead, (uint64_t)pp[0], 0, 10, 0, 0, 0), -L_EINVAL);
    memcpy(at(m + 0x100), "/lib/gconv/conf", 16);
    int64_t vf = sys(c, NR_openat, (uint64_t)(int64_t)L_AT_FDCWD, m + 0x100, L_O_RDONLY, 0, 0, 0);
    CHECK(vf >= 3);
    CHECK_EQ(sys(c, NR_fadvise64, (uint64_t)vf, 0, (uint64_t)-1, 3, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_fadvise64, (uint64_t)vf, 0, 0, 6, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_fadvise64, (uint64_t)vf, 0, 0, 4, 0, 0), 0);
    CHECK_EQ(sys(c, NR_readahead, (uint64_t)vf, 0, 10, 0, 0, 0), 0);
    uint64_t range[2] = { 0, 0 };
    memcpy(at(m + 0x200), range, sizeof range);
    CHECK_EQ(sys(c, NR_cachestat, (uint64_t)vf, m + 0x200, m + 0x300, 0, 0, 0), 0);
    CHECK_EQ(*(uint64_t *)at(m + 0x300), 1);
    CHECK_EQ(sys(c, NR_cachestat, (uint64_t)vf, m + 0x200, m + 0x300, 1, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_cachestat, (uint64_t)vf, 8, m + 0x300, 0, 0, 0), -L_EFAULT);
    CHECK_EQ(sys(c, NR_cachestat, 999, m + 0x200, m + 0x300, 0, 0, 0), -L_EBADF);
    CHECK_EQ(sys(c, NR_cachestat, (uint64_t)pp[0], m + 0x200, m + 0x300, 0, 0, 0), 0);
    CHECK_EQ(*(uint64_t *)at(m + 0x300), 0);
}

#ifndef _WIN32
TEST(process_madvise_and_mrelease_follow_the_pidfd_to_this_process_a_child_or_none)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint64_t a = fresh(c, 1, RW);
    CHECK(a);
    at(a)[0] = 7;
    const uint64_t iov = 0x401000, fds = 0x401100;
    uint64_t v[2] = { a, P };
    memcpy(at(iov), v, sizeof v);
    int64_t self = sys(c, NR_pidfd_open, (uint64_t)lx.pid, 0, 0, 0, 0, 0);
    CHECK(self >= 3);
    CHECK_EQ(sys(c, NR_process_madvise, (uint64_t)self, iov, 1, 4, 0, 0), (int64_t)P);
    CHECK_EQ(at(a)[0], 0);
    CHECK_EQ(sys(c, NR_process_madvise, (uint64_t)self, iov, 1, 20, 0, 0), (int64_t)P);
    CHECK_EQ(sys(c, NR_process_mrelease, (uint64_t)self, 0, 0, 0, 0, 0), -L_EINVAL);
    int64_t tfd = sys(c, NR_pidfd_open, (uint64_t)lx.pid, 0200, 0, 0, 0, 0);
    CHECK(tfd >= 3);
    CHECK_EQ(sys(c, NR_process_madvise, (uint64_t)tfd, iov, 1, 20, 0, 0), (int64_t)P);
    CHECK_EQ(sys(c, NR_pipe2, fds, 0, 0, 0, 0, 0), 0);
    int32_t p[2];
    memcpy(p, at(fds), 8);
    CHECK_EQ(sys(c, NR_process_madvise, (uint64_t)p[0], iov, 1, 20, 0, 0), -L_EBADF);
    CHECK_EQ(sys(c, NR_process_mrelease, (uint64_t)p[0], 0, 0, 0, 0, 0), -L_EBADF);
    int64_t pid = sys(c, NR_clone, L_SIGCHLD, 0, 0, 0, 0, 0);
    if (pid == 0) {
        char b;
        _exit(read(lx_host_fd(p[0]), &b, 1) == 1 ? 0 : 1);
    }
    CHECK(pid > 0);
    int64_t kfd = sys(c, NR_pidfd_open, (uint64_t)pid, 0, 0, 0, 0, 0);
    CHECK(kfd >= 3);
    CHECK_EQ(sys(c, NR_process_madvise, (uint64_t)kfd, iov, 1, 20, 0, 0), -L_EPERM);
    CHECK_EQ(sys(c, NR_process_madvise, (uint64_t)kfd, iov, 1, 4, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_process_madvise, (uint64_t)kfd, iov, 1, 999, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_process_mrelease, (uint64_t)kfd, 0, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(write(lx_host_fd(p[1]), "x", 1), 1);
    CHECK_EQ(sys(c, NR_wait4, (uint64_t)pid, 0, 0, 0, 0, 0), pid);
    CHECK_EQ(sys(c, NR_process_madvise, (uint64_t)kfd, iov, 1, 20, 0, 0), -L_ESRCH);
    CHECK_EQ(sys(c, NR_process_mrelease, (uint64_t)kfd, 0, 0, 0, 0, 0), -L_ESRCH);
}
#endif

TEST(prctl_mdwe_refuses_memory_that_would_gain_exec_and_cannot_be_undone)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    int tramp = rl_arm64_trampoline();
    rl_arm64_set_trampoline(1);
    int64_t rw = sys(c, NR_mmap, 0, 3 * P, L_PROT_READ | L_PROT_WRITE, ANON, ~0ull, 0);
    int64_t rx = sys(c, NR_mmap, 0, P, L_PROT_READ | L_PROT_EXEC, ANON, ~0ull, 0);
    CHECK(rw > 0 && rx > 0);
    CHECK_EQ(sys(c, NR_prctl, 65, 1, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_prctl, 65, 0, 0, 0, 0, 0), -L_EPERM);
    CHECK_EQ(sys(c, NR_prctl, 65, 3, 0, 0, 0, 0), -L_EPERM);
    CHECK_EQ(sys(c, NR_prctl, 65, 1, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_prctl, 66, 0, 0, 0, 0, 0), 1);
    CHECK_EQ(sys(c, NR_mmap, 0, P, L_PROT_READ | L_PROT_WRITE | L_PROT_EXEC, ANON, ~0ull, 0), -L_EACCES);
    int64_t rx2 = sys(c, NR_mmap, 0, P, L_PROT_READ | L_PROT_EXEC, ANON, ~0ull, 0);
    CHECK(rx2 > 0);
    CHECK_EQ(sys(c, NR_mmap, 0, 0, L_PROT_WRITE | L_PROT_EXEC, ANON, ~0ull, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_mprotect, (uint64_t)rw, P, L_PROT_READ | L_PROT_EXEC, 0, 0, 0), -L_EACCES);
    CHECK_EQ(sys(c, NR_mprotect, (uint64_t)rx, P, L_PROT_READ | L_PROT_EXEC, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_mprotect, (uint64_t)rx, P, L_PROT_READ | L_PROT_WRITE | L_PROT_EXEC, 0, 0, 0), -L_EACCES);
    CHECK_EQ(sys(c, NR_mprotect, (uint64_t)rx, P, L_PROT_READ, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_mprotect, (uint64_t)rx, P, L_PROT_READ | L_PROT_EXEC, 0, 0, 0), -L_EACCES);
    CHECK_EQ(sys(c, NR_mprotect, (uint64_t)rw, P, L_PROT_READ, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_mprotect, (uint64_t)rw, 0, L_PROT_EXEC, 0, 0, 0), 0);
    rl_arm64_set_trampoline(tramp);
}

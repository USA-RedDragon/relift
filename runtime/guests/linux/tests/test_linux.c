/**
 * @file test_linux.c
 * @brief The Linux layer over the core and the A64 layer: the initial stack,
 * system call argument and result mapping, errno values, guest memory calls,
 * signal state and process exit, all through rl_svc as a guest's `svc #0`
 * reaches it.
 */
#include "arm64.h"
#include "compat.h"
#include "crash.h"
#include "gorder.h"
#include "hostio.h"
#include "linux_priv.h"
#include "runner.h"
#ifndef _WIN32
#include "stop_report.h"
#endif
#include "stack_fail.h"
#include "sys_proc.h"
#include "thunks/tg.h"

#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

static const rl_linux_segment segments[] = {
    { 0x400000, L_PAGE, 0, L_PAGE, RL_LINUX_RX },
    { 0x401000, 2 * L_PAGE, L_PAGE, L_PAGE, RL_LINUX_RW },
};
static uint8_t image[2 * L_PAGE];
static const uint8_t image_id[32] = { 0 };
static const uint8_t conf_bytes[] = "alias a b\n";
static const char *const conf_paths[] = { "/lib/gconv/conf", "/lib/gconv/real/conf" };
static const char *const sub_paths[] = { "/lib/gconv/sub/a.conf" };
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
    { .name = "data", .role = RL_LINUX_DATA, .paths = conf_paths, .path_count = 2, .file = conf_bytes, .file_size = sizeof conf_bytes - 1 },
    { .name = "data", .role = RL_LINUX_DATA, .paths = sub_paths, .path_count = 1, .file = conf_bytes, .file_size = 3 },
};
static rl_linux_program prog = {
    .name = "prog",
    .exec_path = "/bin/prog",
    .modules = modules,
    .module_count = 3,
    .code_lo = 0x400000,
    .code_hi = 0x403000,
    .stack_size = 0x800000,
    .hwcap = 0xfb,
    .hwcap2 = 0x80,
    .image_id = image_id,
};

static char *g_args[] = { "prog", "one", "two words" };

#ifndef _WIN32
static uint64_t unwind_entry(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    c->pend.kind = RL_PEND_UNWIND;
    c->pend.pc = 0x4321;
    return RL_PENDING;
}

static void linux_unwind(void)
{
    const rl_fn_entry fn = {prog.code_lo, 4, 0, unwind_entry};
    const rl_unit unit = {.abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .fn_count = 1, .fns = &fn};
    const rl_unit *units[] = {&unit};
    rl_linux_program p = prog;
    p.units = units;
    p.unit_count = 1;
    _Exit(rl_linux_main(&p, 3, g_args));
}

TEST(linux_stop_report)
{
    check_stop_report(linux_unwind, "linux", "guest unwind to pc 0x4321");
}
#endif

static rl_ctx *boot(void)
{
    memset(image, 0, sizeof image);
    image[0] = 1;
    image[L_PAGE] = 2;
    rl_ctx *c = NULL;
    if (lx_start(&prog, 3, g_args, &c) != 0)
        return NULL;
    return c;
}

static uint64_t startup_entry(rl_ctx *c, uint8_t *mem)
{
    (void)c;
    (void)mem;
    return RL_OK;
}

static unsigned startup_binds;
#if defined(__linux__)
static bool premature_watch;
static void observe_stack_failure(void) { premature_watch = rl_cw_query(prog.code_lo).kind != RL_CW_NONE; }
#endif
static void startup_bind(void) { startup_binds++; }

TEST(linux_start_rejects_a_later_bad_map_without_publishing_thunks_or_code)
{
    const uint64_t pc = prog.code_lo, thunk = pc + L_PAGE;
    const rl_fn_entry entry = {pc, 4, 0, startup_entry};
    const rl_fn_info info = {pc, pc, 4, 0, startup_entry, "main", "main"};
    const rl_fn_map first_map = {RL_FN_MAP_VERSION, 1, &info, "main", "main", pc, NULL, NULL};
    rl_fn_map later_map = {0, 0, NULL, "later", "later", pc, NULL, NULL};
    const rl_fn_map *first_maps[] = {&first_map}, *later_maps[] = {&later_map};
    const rl_unit first = {.abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .fn_count = 1,
                           .fns = &entry, .map_count = 1, .maps = first_maps};
    const rl_unit later = {.abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .map_count = 1, .maps = later_maps};
    const rl_unit *units[] = {&first, &later};
    const tg_fn thunk_fns[] = {{"wrapped", startup_entry}};
    tg_data data[] = {{"variable", 4, 0}};
    const tg_lib lib = {.soname = "test.so", .count = 1, .fns = thunk_fns, .data_count = 1, .data = data, .bind = startup_bind};
    const void *libs[] = {&lib};
    const rl_linux_sym symbols[] = {{"test.so", "variable", thunk + 0x100}};
    rl_linux_program p = prog;
    p.units = units;
    p.unit_count = 2;
    p.thunk_base = thunk;
    p.thunk_slots = 1;
    p.thunk_libs = libs;
    p.thunk_lib_count = 1;
    p.syms = symbols;
    p.sym_count = 1;
    rl_ctx *c = NULL;
    CHECK_EQ(lx_start(&p, 3, g_args, &c), 1);
    CHECK(rl_dispatch_find(thunk) == NULL);
    CHECK(rl_dispatch_image() == NULL);
    CHECK_EQ(rl_dispatch_set(pc + 4, startup_entry), -1);
    CHECK_EQ(startup_binds, 0);
    CHECK_EQ(data[0].at, 0);
    rl_fn_hit hit;
    CHECK(!rl_fn_find_guest(pc, &hit));
    later_map.version = RL_FN_MAP_VERSION;
#if defined(__linux__)
    char *args[FAIL_ARGC];
    for (int i = 0; i < FAIL_ARGC; i++)
        args[i] = g_args[0];
    observe_failure = observe_stack_failure;
    fail_argp = true;
    CHECK_EQ(lx_start(&p, FAIL_ARGC, args, &c), 1);
    CHECK(!fail_argp);
    CHECK(!premature_watch);
    CHECK(!rl_dispatch_find(thunk) && !rl_dispatch_image() && !rl_dispatch_find(pc));
    CHECK_EQ(lx_thunk_lookup("test.so", "wrapped"), 0);
    CHECK_EQ(lx_thunk_symbol("test.so", "variable"), 0);
    CHECK(!lx_thunk_lib_wrapped("test.so"));
    CHECK_EQ(rl_cw_query(pc).kind, RL_CW_NONE);
    CHECK_EQ(rl_dispatch_set(pc + 4, startup_entry), -1);
    CHECK_EQ(startup_binds, 0);
    CHECK_EQ(data[0].at, 0);
    CHECK(!rl_fn_find_guest(pc, &hit));
#endif
    CHECK_EQ(lx_start(&p, 3, g_args, &c), 0);
    CHECK(c != NULL);
    CHECK(rl_dispatch_image() != NULL);
    CHECK(rl_dispatch_find(thunk) == startup_entry);
    CHECK_EQ(lx_thunk_lookup("test.so", "wrapped"), thunk);
    CHECK_EQ(lx_thunk_symbol("test.so", "variable"), symbols[0].addr);
    CHECK(lx_thunk_lib_wrapped("test.so"));
    CHECK_EQ(rl_cw_query(pc).kind, RL_CW_FILE);
    CHECK(rl_dispatch_find(pc) == startup_entry);
    CHECK_EQ(rl_dispatch_set(pc + 4, startup_entry), 0);
    CHECK_EQ(startup_binds, 1);
    CHECK_EQ(data[0].at, symbols[0].addr);
    CHECK(rl_fn_find_guest(pc, &hit) && hit.map == &first_map);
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

static uint64_t rd64(uint64_t a) { return rl_ld64(rl_mem_base(), a); }

static const char *cstr(uint64_t a) { return (const char *)(rl_mem_base() + a); }

static uint64_t put_str(uint64_t at, const char *s)
{
    rl_vm_kernel_write(&lx.vm, at, s, strlen(s) + 1);
    return at;
}

TEST(program_files_open_by_path_and_directories_list_what_lies_under_them)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint64_t at = 0x401000;
    put_str(at, "/lib/./gconv/conf");
    int64_t fd = sys(c, NR_openat, (uint64_t)(int64_t)L_AT_FDCWD, at, L_O_RDONLY, 0, 0, 0);
    CHECK(fd >= 3);
    CHECK_EQ(sys(c, NR_read, (uint64_t)fd, 0x401100, 64, 0, 0, 0), 10);
    CHECK(memcmp(cstr(0x401100), "alias a b\n", 10) == 0);
    CHECK_EQ(sys(c, NR_read, (uint64_t)fd, 0x401100, 64, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_lseek, (uint64_t)fd, 6, 0, 0, 0, 0), 6);
    CHECK_EQ(sys(c, NR_read, (uint64_t)fd, 0x401100, 64, 0, 0, 0), 4);
    CHECK_EQ(sys(c, NR_fstat, (uint64_t)fd, 0x401200, 0, 0, 0, 0), 0);
    l_stat st;
    memcpy(&st, cstr(0x401200), sizeof st);
    CHECK_EQ(st.st_size, 10);
    CHECK_EQ(sys(c, NR_close, (uint64_t)fd, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_read, (uint64_t)fd, 0x401100, 64, 0, 0, 0), -L_EBADF);
    put_str(at, "/lib/gconv/real/conf");
    fd = sys(c, NR_openat, (uint64_t)(int64_t)L_AT_FDCWD, at, L_O_RDONLY, 0, 0, 0);
    CHECK(fd >= 3);
    CHECK_EQ(sys(c, NR_close, (uint64_t)fd, 0, 0, 0, 0, 0), 0);
    put_str(at, "/lib/gconv");
    fd = sys(c, NR_openat, (uint64_t)(int64_t)L_AT_FDCWD, at, L_O_RDONLY | L_O_DIRECTORY, 0, 0, 0);
    CHECK(fd >= 3);
    int64_t n = sys(c, NR_getdents64, (uint64_t)fd, 0x402000, 1024, 0, 0, 0);
    CHECK(n > 0);
    char names[8][32];
    int count = 0;
    for (int64_t off = 0; off < n && count < 8;) {
        uint16_t reclen;
        memcpy(&reclen, cstr(0x402000 + (uint64_t)off + 16), 2);
        strcpy(names[count++], cstr(0x402000 + (uint64_t)off + 19));
        off += reclen;
    }
    CHECK_EQ(count, 5);
    CHECK(strcmp(names[0], ".") == 0 && strcmp(names[1], "..") == 0);
    CHECK(strcmp(names[2], "conf") == 0 && strcmp(names[3], "real") == 0 && strcmp(names[4], "sub") == 0);
    CHECK_EQ(sys(c, NR_getdents64, (uint64_t)fd, 0x402000, 1024, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_close, (uint64_t)fd, 0, 0, 0, 0, 0), 0);
    put_str(at, "/lib/gconv/missing");
    CHECK_EQ(sys(c, NR_openat, (uint64_t)(int64_t)L_AT_FDCWD, at, L_O_RDONLY, 0, 0, 0), -L_ENOENT);
}

TEST(initial_stack_holds_argc_argv_envp_and_auxv)
{
    setenv("RELIFT_LX_TEST", "value", 1);
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint64_t sp = c->sp;
    CHECK_EQ(sp % 16, 0);
    CHECK_EQ(rd64(sp), 3);
    CHECK(strcmp(cstr(rd64(sp + 8)), "prog") == 0);
    CHECK(strcmp(cstr(rd64(sp + 16)), "one") == 0);
    CHECK(strcmp(cstr(rd64(sp + 24)), "two words") == 0);
    CHECK_EQ(rd64(sp + 32), 0);
    uint64_t env = sp + 40;
    bool found = false;
    while (rd64(env)) {
        if (strcmp(cstr(rd64(env)), "RELIFT_LX_TEST=value") == 0)
            found = true;
        env += 8;
    }
    CHECK(found);
    uint64_t aux = env + 8;
    uint64_t pagesz = 0, entry = 0, phdr = 0, phnum = 0, phent = 0, hwcap = 0, hwcap2 = 0, random = 0, uid = 99, euid = 98, secure = 99;
    int n = 0;
    for (; rd64(aux); aux += 16, n++) {
        uint64_t v = rd64(aux + 8);
        switch (rd64(aux)) {
        case L_AT_PAGESZ: pagesz = v; break;
        case L_AT_ENTRY: entry = v; break;
        case L_AT_PHDR: phdr = v; break;
        case L_AT_PHNUM: phnum = v; break;
        case L_AT_PHENT: phent = v; break;
        case L_AT_HWCAP: hwcap = v; break;
        case L_AT_HWCAP2: hwcap2 = v; break;
        case L_AT_RANDOM: random = v; break;
        case L_AT_UID: uid = v; break;
        case L_AT_EUID: euid = v; break;
        case L_AT_SECURE: secure = v; break;
        default: break;
        }
    }
    CHECK(n >= 14);
    CHECK_EQ(rd64(aux + 8), 0);
    CHECK_EQ(pagesz, 4096);
    CHECK_EQ(entry, 0x400000);
    CHECK_EQ(phdr, 0x400040);
    CHECK_EQ(phnum, 3);
    CHECK_EQ(phent, 56);
    CHECK_EQ(hwcap, 0xfb);
    CHECK_EQ(hwcap2, 0x80);
    CHECK_EQ(secure, 0);
    CHECK_EQ(uid, euid);
    CHECK(lx_ok(random, 16, RL_VM_R));
    CHECK(lx_ok(sp, lx.stack_hi - sp, RL_VM_W));
    CHECK(!lx_ok(lx.stack_lo - 1, 1, RL_VM_R));
}

TEST(the_program_loads_with_its_segment_permissions_and_zero_bss)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    CHECK(lx_ok(0x400000, L_PAGE, RL_VM_R | RL_VM_X));
    CHECK(!lx_ok(0x400000, 1, RL_VM_W));
    CHECK(lx_ok(0x401000, 2 * L_PAGE, RL_VM_W));
    CHECK(!lx_ok(0x401000, 1, RL_VM_X));
    CHECK_EQ(rl_ld8(rl_mem_base(), 0x400000), 1);
    CHECK_EQ(rl_ld8(rl_mem_base(), 0x401000), 2);
    CHECK_EQ(rl_ld8(rl_mem_base(), 0x402000), 0);
    CHECK(lx.brk_start >= 0x403000);
}

TEST(unknown_system_calls_fail_with_enosys_and_errors_are_negated_linux_values)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    CHECK_EQ(sys(c, 9999, 0, 0, 0, 0, 0, 0), -L_ENOSYS);
    CHECK_EQ(sys(c, NR_read, 77, 0x401000, 1, 0, 0, 0), -L_EBADF);
    CHECK_EQ(sys(c, NR_close, 77, 0, 0, 0, 0, 0), -L_EBADF);
    put_str(0x401000, "/nonexistent/relift-lx");
    CHECK_EQ(sys(c, NR_openat, (uint64_t)(int64_t)L_AT_FDCWD, 0x401000, L_O_RDONLY, 0, 0, 0), -L_ENOENT);
    CHECK_EQ(sys(c, NR_openat, (uint64_t)(int64_t)L_AT_FDCWD, 0x10, L_O_RDONLY, 0, 0, 0), -L_EFAULT);
    CHECK_EQ(sys(c, NR_write, 1, 0x10, 4, 0, 0, 0), -L_EFAULT);
    CHECK_EQ(sys(c, NR_lseek, 1, 0, 7, 0, 0, 0) < 0, 1);
    CHECK_EQ(sys(c, NR_mmap, 0, 0, L_PROT_READ, L_MAP_PRIVATE | L_MAP_ANONYMOUS, (uint64_t)-1, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_unlinkat, (uint64_t)(int64_t)L_AT_FDCWD, 0x401000, 0, 0, 0, 0), -L_ENOENT);
}

TEST(prctl_keeps_dumpable_and_no_new_privs_and_reads_the_bounding_set)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    CHECK_EQ(sys(c, NR_prctl, L_PR_GET_DUMPABLE, 0, 0, 0, 0, 0), 1);
    CHECK_EQ(sys(c, NR_prctl, L_PR_SET_DUMPABLE, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_prctl, L_PR_GET_DUMPABLE, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_prctl, L_PR_SET_DUMPABLE, 2, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_prctl, L_PR_SET_DUMPABLE, 1, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_prctl, L_PR_CAPBSET_READ, 0, 0, 0, 0, 0), 1);
    CHECK_EQ(sys(c, NR_prctl, L_PR_CAPBSET_READ, L_CAP_LAST_CAP, 0, 0, 0, 0), 1);
    CHECK_EQ(sys(c, NR_prctl, L_PR_CAPBSET_READ, L_CAP_LAST_CAP + 1, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_prctl, L_PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_prctl, L_PR_SET_NO_NEW_PRIVS, 0, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_prctl, L_PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_prctl, L_PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0, 0), 1);
    CHECK_EQ(sys(c, NR_prctl, 0x53564d41, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_prctl, 79, 0, 0, 0, 0, 0), -L_EINVAL);
}

TEST(host_errno_values_map_to_linux_values)
{
    CHECK_EQ(lx_errno(ENOENT), 2);
    CHECK_EQ(lx_errno(EAGAIN), 11);
    CHECK_EQ(lx_errno(EEXIST), 17);
    CHECK_EQ(lx_errno(ENOTDIR), 20);
    CHECK_EQ(lx_errno(EINVAL), 22);
    CHECK_EQ(lx_errno(ERANGE), 34);
    CHECK_EQ(lx_errno(ENOSYS), 38);
    CHECK_EQ(lx_errno(ENOTEMPTY), 39);
    CHECK_EQ(lx_errno(ELOOP), 40);
    CHECK_EQ(lx_errno(EPIPE), 32);
    CHECK_EQ(lx_errno(ETIMEDOUT), 110);
    CHECK_EQ(lx_errno(ENAMETOOLONG), 36);
}

TEST(pipes_carry_bytes_through_read_write_readv_and_writev)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    CHECK_EQ(sys(c, NR_pipe2, 0x401000, 0, 0, 0, 0, 0), 0);
    int32_t fds[2];
    memcpy(fds, rl_mem_base() + 0x401000, 8);
    CHECK(fds[0] >= 3 && fds[1] >= 3 && fds[0] != fds[1]);
    put_str(0x401100, "hello");
    CHECK_EQ(sys(c, NR_write, (uint64_t)fds[1], 0x401100, 5, 0, 0, 0), 5);
    CHECK_EQ(sys(c, NR_read, (uint64_t)fds[0], 0x401200, 16, 0, 0, 0), 5);
    CHECK(memcmp(rl_mem_base() + 0x401200, "hello", 5) == 0);
    uint64_t iov[4] = { 0x401100, 2, 0x401103, 2 };
    rl_vm_kernel_write(&lx.vm, 0x401300, iov, sizeof iov);
    CHECK_EQ(sys(c, NR_writev, (uint64_t)fds[1], 0x401300, 2, 0, 0, 0), 4);
    uint64_t riov[4] = { 0x401400, 3, 0x401410, 8 };
    rl_vm_kernel_write(&lx.vm, 0x401320, riov, sizeof riov);
    CHECK_EQ(sys(c, NR_readv, (uint64_t)fds[0], 0x401320, 2, 0, 0, 0), 4);
    CHECK(memcmp(rl_mem_base() + 0x401400, "hel", 3) == 0);
    CHECK(rl_ld8(rl_mem_base(), 0x401410) == 'o');
    CHECK_EQ(sys(c, NR_close, (uint64_t)fds[0], 0, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_close, (uint64_t)fds[0], 0, 0, 0, 0, 0), -L_EBADF);
    CHECK_EQ(sys(c, NR_close, (uint64_t)fds[1], 0, 0, 0, 0, 0), 0);
}

TEST(fstat_reports_the_aarch64_layout)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    CHECK_EQ(sys(c, NR_pipe2, 0x401000, 0, 0, 0, 0, 0), 0);
    int32_t fds[2];
    memcpy(fds, rl_mem_base() + 0x401000, 8);
    CHECK_EQ(sys(c, NR_fstat, (uint64_t)fds[0], 0x401100, 0, 0, 0, 0), 0);
    l_stat st;
    memcpy(&st, rl_mem_base() + 0x401100, sizeof st);
    CHECK_EQ(st.st_mode & L_S_IFMT, L_S_IFIFO);
    CHECK_EQ(offsetof(l_stat, st_mode), 16);
    CHECK_EQ(offsetof(l_stat, st_size), 48);
    CHECK_EQ(offsetof(l_stat, st_blksize), 56);
    CHECK_EQ(offsetof(l_stat, st_atime_sec), 72);
}

/** @brief The bytes at guest address a, as a host array. */
static const uint8_t *gbytes(uint64_t a) { return rl_mem_base() + a; }

/** @brief Whether the n bytes at guest address a are want, most significant first when big, else least first. */
static bool holds(uint64_t a, uint64_t want, unsigned n, bool big)
{
    for (unsigned i = 0; i < n; i++) {
        unsigned shift = 8 * (big ? n - 1 - i : i);
        if (gbytes(a)[i] != (uint8_t)(want >> shift))
            return false;
    }
    return true;
}

TEST(the_guest_byte_order_layer_writes_and_reads_both_orders)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    const uint64_t at = 0x401000;
    for (int big = 0; big < 2; big++) {
        lx_guest_big = big;
        CHECK(lx_put_u16(at, 0x1234));
        CHECK(holds(at, 0x1234, 2, big));
        CHECK(lx_put_u32(at, 0x11223344u));
        CHECK(holds(at, 0x11223344u, 4, big));
        CHECK(lx_put_u64(at, 0x0102030405060708ull));
        CHECK(holds(at, 0x0102030405060708ull, 8, big));
        uint16_t h;
        uint32_t w;
        uint64_t q;
        CHECK(lx_get_u64(at, &q));
        CHECK_EQ(q, 0x0102030405060708ull);
        CHECK(lx_get_u32(at, &w));
        CHECK_EQ(w, big ? 0x01020304u : 0x05060708u);
        CHECK(lx_get_u16(at, &h));
        CHECK_EQ(h, big ? 0x0102 : 0x0708);

        CHECK_EQ(lx_layout_bytes("q2w4b"), 20);
        CHECK_EQ(lx_layout_bytes("2q4w3q2w7q2w"), sizeof(l_stat));
        CHECK_EQ(lx_layout_bytes("z"), 0);
        struct {
            uint64_t q;
            uint32_t w[2];
            uint8_t b[4];
            uint16_t h[2];
        } s = { 0xa1a2a3a4a5a6a7a8ull, { 0xb1b2b3b4u, 0xc1c2c3c4u }, { 1, 2, 3, 4 }, { 0xd1d2, 0xe1e2 } }, back;
        CHECK(lx_put_as(at, &s, "q2w4b2h"));
        CHECK(holds(at, s.q, 8, big));
        CHECK(holds(at + 8, s.w[0], 4, big));
        CHECK(holds(at + 12, s.w[1], 4, big));
        CHECK(memcmp(gbytes(at + 16), s.b, 4) == 0);
        CHECK(holds(at + 20, 0xd1d2, 2, big));
        CHECK(holds(at + 22, 0xe1e2, 2, big));
        CHECK(lx_get_as(&back, at, "q2w4b2h"));
        CHECK(memcmp(&back, &s, 24) == 0);

        CHECK(lx_put_timespec(at, 5, 6));
        CHECK(holds(at, 5, 8, big));
        CHECK(holds(at + 8, 6, 8, big));
        l_timespec ts;
        CHECK(lx_get_timespec(at, &ts));
        CHECK_EQ(ts.sec, 5);
        CHECK_EQ(ts.nsec, 6);

        CHECK(lx_put_sigset(at, 0x8000000000000001ull));
        CHECK(holds(at, 0x8000000000000001ull, 8, big));
        uint64_t bits[2] = { 0x5ull, 0x1ull << 63 }, bits_back[2];
        CHECK(lx_put_bitmap(at, bits, 16));
        CHECK(holds(at + 8, 0x1ull << 63, 8, big));
        CHECK(lx_get_bitmap(at, bits_back, 16));
        CHECK_EQ(bits_back[0], bits[0]);
        CHECK_EQ(bits_back[1], bits[1]);

        l_stat st;
        memset(&st, 0, sizeof st);
        st.st_ino = 0x77;
        st.st_mode = L_S_IFREG | 0644;
        st.st_size = 0x123456789ll;
        st.st_blksize = 4096;
        st.st_mtime_ns = 999;
        CHECK(lx_put_stat(at, &st));
        CHECK(holds(at + offsetof(l_stat, st_ino), 0x77, 8, big));
        CHECK(holds(at + offsetof(l_stat, st_mode), L_S_IFREG | 0644, 4, big));
        CHECK(holds(at + offsetof(l_stat, st_size), 0x123456789ull, 8, big));
        CHECK(holds(at + offsetof(l_stat, st_blksize), 4096, 4, big));
        CHECK(holds(at + offsetof(l_stat, st_mtime_ns), 999, 8, big));

        int32_t head[3] = { L_SIGUSR1, 0, L_SI_TKILL };
        CHECK(lx_put_siginfo(at, head, 42, 1000));
        CHECK(holds(at, L_SIGUSR1, 4, big));
        CHECK(holds(at + 8, (uint32_t)L_SI_TKILL, 4, big));
        CHECK(holds(at + lx_siginfo_union_offset(), 42, 4, big));
        CHECK(holds(at + lx_siginfo_union_offset() + 4, 1000, 4, big));

        CHECK_EQ(sys(c, NR_pipe2, at, 0, 0, 0, 0, 0), 0);
        uint32_t fds[2];
        CHECK(lx_get_u32s(at, fds, 2));
        CHECK(holds(at, fds[0], 4, big));
        CHECK(fds[0] > 2 && fds[1] == fds[0] + 1);
        CHECK_EQ(sys(c, NR_fstat, fds[0], at + 0x100, 0, 0, 0, 0), 0);
        uint32_t mode;
        CHECK(lx_get_u32(at + 0x100 + offsetof(l_stat, st_mode), &mode));
        CHECK_EQ(mode & L_S_IFMT, L_S_IFIFO);
        CHECK(lx_put_sigset(at + 0x200, 1ull << (L_SIGUSR2 - 1)));
        CHECK_EQ(sys(c, NR_rt_sigprocmask, L_SIG_SETMASK, at + 0x200, at + 0x208, 8, 0, 0), 0);
        CHECK_EQ(sys(c, NR_rt_sigprocmask, L_SIG_BLOCK, 0, at + 0x208, 8, 0, 0), 0);
        uint64_t mask;
        CHECK(lx_get_sigset(at + 0x208, &mask));
        CHECK_EQ(mask, 1ull << (L_SIGUSR2 - 1));
        CHECK(holds(at + 0x208, 1ull << (L_SIGUSR2 - 1), 8, big));
        CHECK_EQ(sys(c, NR_close, fds[0], 0, 0, 0, 0, 0), 0);
        CHECK_EQ(sys(c, NR_close, fds[1], 0, 0, 0, 0, 0), 0);
    }
    lx_guest_big = false;
}

TEST(mmap_brk_mprotect_and_munmap_follow_linux)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    int64_t start = sys(c, NR_brk, 0, 0, 0, 0, 0, 0);
    CHECK_EQ((uint64_t)start, lx.brk_start);
    CHECK_EQ(sys(c, NR_brk, (uint64_t)start + 100, 0, 0, 0, 0, 0), start + 100);
    CHECK(lx_ok((uint64_t)start, 100, RL_VM_W));
    CHECK_EQ(sys(c, NR_brk, (uint64_t)start - 1, 0, 0, 0, 0, 0), start + 100);
    int64_t a = sys(c, NR_mmap, 0, 3 * L_PAGE, L_PROT_READ | L_PROT_WRITE, L_MAP_PRIVATE | L_MAP_ANONYMOUS, (uint64_t)-1, 0);
    CHECK(a > 0 && (a & 0xfff) == 0);
    CHECK(lx_ok((uint64_t)a, 3 * L_PAGE, RL_VM_W));
    CHECK_EQ(rl_ld8(rl_mem_base(), (uint64_t)a + 5000), 0);
    int64_t b = sys(c, NR_mmap, 0, L_PAGE, L_PROT_READ, L_MAP_PRIVATE | L_MAP_ANONYMOUS, (uint64_t)-1, 0);
    CHECK(b > 0 && (uint64_t)b + L_PAGE <= (uint64_t)a);
    CHECK(!lx_ok((uint64_t)b, 1, RL_VM_W));
    CHECK_EQ(sys(c, NR_mprotect, (uint64_t)a, L_PAGE, L_PROT_READ, 0, 0, 0), 0);
    CHECK(!lx_ok((uint64_t)a, 1, RL_VM_W));
    CHECK(lx_ok((uint64_t)a + L_PAGE, 1, RL_VM_W));
    CHECK(lx_ok((uint64_t)a + L_PAGE - 1, 2, RL_VM_R));
    CHECK(!lx_ok((uint64_t)a + L_PAGE - 1, 2, RL_VM_W));
    CHECK(lx_ok(UINT64_MAX, 0, RL_VM_W));
    CHECK(!lx_ok(UINT64_MAX - 1, 8, RL_VM_R));
    CHECK_EQ(sys(c, NR_mprotect, (uint64_t)a + 1, L_PAGE, L_PROT_READ, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_munmap, (uint64_t)a + L_PAGE, L_PAGE, 0, 0, 0, 0), 0);
    CHECK(!lx_ok((uint64_t)a + L_PAGE, 1, RL_VM_R));
    CHECK(!lx_ok((uint64_t)a + L_PAGE - 1, 2, RL_VM_R));
    CHECK_EQ(sys(c, NR_mprotect, (uint64_t)a, 3 * L_PAGE, L_PROT_READ, 0, 0, 0), -L_ENOMEM);
    int64_t f = sys(c, NR_mmap, (uint64_t)a + L_PAGE, L_PAGE, L_PROT_READ | L_PROT_WRITE, L_MAP_PRIVATE | L_MAP_ANONYMOUS | L_MAP_FIXED, (uint64_t)-1, 0);
    CHECK_EQ(f, a + (int64_t)L_PAGE);
    CHECK_EQ(sys(c, NR_munmap, 0x400001, 1, 0, 0, 0, 0), -L_EINVAL);
}

TEST(exit_group_ends_the_process_with_the_low_eight_bits_of_the_status)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    CHECK_EQ(sys(c, NR_exit_group, 0x1ff, 0, 0, 0, 0, 0), INT64_MIN);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
    CHECK_EQ(c->pend.code, 0xff);
}

TEST(identity_and_information_calls)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    CHECK_EQ(sys(c, NR_getpid, 0, 0, 0, 0, 0, 0), lx.pid);
    CHECK_EQ(sys(c, NR_gettid, 0, 0, 0, 0, 0, 0), lx.pid);
    CHECK_EQ(sys(c, NR_uname, 0x401000, 0, 0, 0, 0, 0), 0);
    l_utsname u;
    memcpy(&u, rl_mem_base() + 0x401000, sizeof u);
    CHECK(strcmp(u.sysname, "Linux") == 0);
    CHECK(strcmp(u.machine, "aarch64") == 0);
    CHECK_EQ(sizeof u, 390);
    CHECK_EQ(sys(c, NR_getrandom, 0x401200, 32, 0, 0, 0, 0), 32);
    CHECK_EQ(sys(c, NR_getrandom, 0x401200, 32, 0x80, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_clock_gettime, L_CLOCK_MONOTONIC, 0x401300, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_clock_gettime, 99, 0x401300, 0, 0, 0, 0), -L_EINVAL);
    int64_t ts[2];
    CHECK_EQ(sys(c, NR_clock_gettime, L_CLOCK_REALTIME, 0x401300, 0, 0, 0, 0), 0);
    memcpy(ts, rl_mem_base() + 0x401300, 16);
    CHECK(ts[0] > 1577836800 && ts[1] >= 0 && ts[1] < 1000000000);
    CHECK_EQ(sys(c, NR_ioctl, 1, 0x1234, 0, 0, 0, 0), -L_ENOTTY);
    CHECK_EQ(sys(c, NR_futex, 0x401000, L_FUTEX_WAKE | L_FUTEX_PRIVATE, 1, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_futex, 0x401000, L_FUTEX_WAIT | L_FUTEX_PRIVATE, 12345, 0, 0, 0), -L_EAGAIN);
}

/** @brief A pid no host has: Linux's pid_max is at most 2^22 and macOS's 99999, so kill never finds a process (lx.pid + 1000 could be one: -EPERM). */
#define NO_SUCH_PID 2000000000ull

TEST(signal_masks_and_actions_round_trip_and_default_actions_end_the_process)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint64_t set = (1ull << (L_SIGUSR1 - 1)) | (1ull << (L_SIGKILL - 1));
    rl_vm_kernel_write(&lx.vm, 0x401000, &set, 8);
    CHECK_EQ(sys(c, NR_rt_sigprocmask, L_SIG_BLOCK, 0x401000, 0x401008, 8, 0, 0), 0);
    uint64_t old;
    memcpy(&old, rl_mem_base() + 0x401008, 8);
    CHECK_EQ(old, 0);
    CHECK_EQ(lx_cur()->blocked, 1ull << (L_SIGUSR1 - 1));
    CHECK_EQ(sys(c, NR_rt_sigprocmask, L_SIG_BLOCK, 0x401000, 0, 4, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_kill, (uint64_t)lx.pid, L_SIGUSR1, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_rt_sigpending, 0x401020, 8, 0, 0, 0, 0), 0);
    uint64_t pend;
    memcpy(&pend, rl_mem_base() + 0x401020, 8);
    CHECK_EQ(pend, 1ull << (L_SIGUSR1 - 1));
    uint64_t act[4] = { L_SIG_IGN, 0, 0, 0 };
    rl_vm_kernel_write(&lx.vm, 0x401040, act, sizeof act);
    CHECK_EQ(sys(c, NR_rt_sigaction, L_SIGUSR1, 0x401040, 0x401080, 8, 0, 0), 0);
    uint64_t prev[4];
    memcpy(prev, rl_mem_base() + 0x401080, sizeof prev);
    CHECK_EQ(prev[0], L_SIG_DFL);
    CHECK_EQ(sys(c, NR_rt_sigaction, L_SIGKILL, 0x401040, 0, 8, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_rt_sigaction, 65, 0x401040, 0, 8, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_kill, NO_SUCH_PID, L_SIGUSR1, 0, 0, 0, 0), -L_ESRCH);
    uint64_t none = 0;
    rl_vm_kernel_write(&lx.vm, 0x401000, &none, 8);
    CHECK_EQ(sys(c, NR_rt_sigprocmask, L_SIG_SETMASK, 0x401000, 0, 8, 0, 0), 0);
    CHECK_EQ(sys(c, NR_getpid, 0, 0, 0, 0, 0, 0), lx.pid);
    CHECK_EQ(sys(c, NR_rt_sigaction, L_SIGUSR2, 0, 0, 8, 0, 0), 0);
    CHECK_EQ(sys(c, NR_kill, (uint64_t)lx.pid, L_SIGUSR2, 0, 0, 0, 0), INT64_MIN);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
    CHECK_EQ(c->pend.code, 128 + L_SIGUSR2);
}

TEST(the_kernel_header_values_match_the_uapi_headers_where_the_host_has_them)
{
#if defined(__linux__) && defined(__has_include)
#if __has_include(<asm-generic/errno.h>)
#include <asm-generic/errno.h>
    CHECK_EQ(L_ENOSYS, 38);
    CHECK_EQ(L_ENOTEMPTY, ENOTEMPTY);
    CHECK_EQ(L_ELOOP, ELOOP);
    CHECK_EQ(L_ENOTSUP, 95);
    CHECK_EQ(L_ETIMEDOUT, ETIMEDOUT);
    CHECK_EQ(L_EOVERFLOW, EOVERFLOW);
    CHECK_EQ(L_EAFNOSUPPORT, EAFNOSUPPORT);
    CHECK_EQ(L_ECONNREFUSED, ECONNREFUSED);
    CHECK_EQ(L_EINPROGRESS, EINPROGRESS);
    CHECK_EQ(L_ENOTCONN, ENOTCONN);
    CHECK_EQ(L_EADDRINUSE, EADDRINUSE);
#endif
#if __has_include(<asm-generic/unistd.h>)
#define __ARCH_WANT_NEW_STAT
#define __SYSCALL(nr, sym)
#define __SC_COMP(nr, sym, comp)
#define __SC_3264(nr, sym32, sym64)
#define __SC_COMP_3264(nr, sym32, sym64, comp)
#include <asm-generic/unistd.h>
    CHECK_EQ(NR_read, __NR_read);
    CHECK_EQ(NR_write, __NR_write);
    CHECK_EQ(NR_openat, __NR_openat);
    CHECK_EQ(NR_mmap, __NR_mmap);
    CHECK_EQ(NR_brk, __NR_brk);
    CHECK_EQ(NR_exit_group, __NR_exit_group);
    CHECK_EQ(NR_rt_sigaction, __NR_rt_sigaction);
    CHECK_EQ(NR_clock_gettime, __NR_clock_gettime);
    CHECK_EQ(NR_getrandom, __NR_getrandom);
    CHECK_EQ(NR_newfstatat, __NR_newfstatat);
    CHECK_EQ(NR_statx, __NR_statx);
    CHECK_EQ(NR_futex, __NR_futex);
    CHECK_EQ(NR_ppoll, __NR_ppoll);
    CHECK_EQ(NR_mknodat, __NR_mknodat);
    CHECK_EQ(NR_symlinkat, __NR_symlinkat);
    CHECK_EQ(NR_linkat, __NR_linkat);
    CHECK_EQ(NR_statfs, __NR_statfs);
    CHECK_EQ(NR_fstatfs, __NR_fstatfs);
    CHECK_EQ(NR_getitimer, __NR_getitimer);
    CHECK_EQ(NR_setitimer, __NR_setitimer);
    CHECK_EQ(NR_execve, __NR_execve);
    CHECK_EQ(NR_wait4, __NR_wait4);
    CHECK_EQ(NR_setpgid, __NR_setpgid);
    CHECK_EQ(NR_getpgid, __NR_getpgid);
    CHECK_EQ(NR_getsid, __NR_getsid);
    CHECK_EQ(NR_setsid, __NR_setsid);
    CHECK_EQ(NR_close_range, __NR_close_range);
    CHECK_EQ(NR_socket, __NR_socket);
    CHECK_EQ(NR_socketpair, __NR_socketpair);
    CHECK_EQ(NR_accept4, __NR_accept4);
    CHECK_EQ(NR_recvmsg, __NR_recvmsg);
    CHECK_EQ(NR_sendmsg, __NR_sendmsg);
    CHECK_EQ(NR_shutdown, __NR_shutdown);
    CHECK_EQ(NR_getsockopt, __NR_getsockopt);
#endif
#endif
}

TEST(ptrace_rejects_same_group_and_requires_an_attached_target)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint32_t pid = (uint32_t)lx.pid;
    CHECK_EQ(sys(c, 117, 16, pid, 0, 0, 0, 0), -L_EPERM);
    CHECK_EQ(sys(c, 117, 16, -1, 0, 0, 0, 0), -L_ESRCH);
    CHECK_EQ(sys(c, 117, 0x4206, pid, 1, 0, 0, 0), -L_EIO);
    CHECK_EQ(sys(c, 117, 0x4206, -1, 1, 0, 0, 0), -L_ESRCH);
    CHECK_EQ(sys(c, 117, 0x4206, pid, 0, 0x10000, 0, 0), -L_EIO);
    CHECK_EQ(sys(c, 117, 0x4206, pid, 0, 0x200000, 0, 0), -L_EPERM);
    CHECK_EQ(sys(c, 117, 0x4206, pid, 0, 0x400000, 0, 0), -L_EIO);
    CHECK_EQ(sys(c, 117, 0x4207, pid, 0, 0, 0, 0), -L_ESRCH);
    CHECK_EQ(sys(c, 117, 2, pid, 1, 1, 0, 0), -L_ESRCH);
    CHECK_EQ(sys(c, 117, 7, pid, 0, 999, 0, 0), -L_ESRCH);
    CHECK_EQ(sys(c, 117, 9, pid, 0, 0, 0, 0), -L_ESRCH);
    CHECK_EQ(sys(c, 117, -1, pid, 0, 0, 0, 0), -L_ESRCH);
}

TEST(seccomp_exec_restores_the_reserved_filter_chain_before_guest_entry)
{
    const char *state = "mask=0;sc=2:0004:200000000000000015000001ac0000000600000048000500060000000000ff7f;fds=";
    CHECK_EQ(setenv("RELIFT_LINUX_EXEC", state, 1), 0);
    rl_ctx *c = boot();
    CHECK(c != NULL);
    CHECK(getenv("RELIFT_LINUX_EXEC") == NULL);
    CHECK_EQ(sys(c, NR_getpid, 0, 0, 0, 0, 0, 0), -72);
    CHECK_EQ(sys(c, NR_prctl, 21, 0, 0, 0, 0, 0), 2);
}

TEST(seccomp_checks_filters_and_runs_the_snapshot_before_dispatch)
{
    const char *path = prog.exec_path;
    prog.exec_path = ".";
    rl_ctx *c = boot();
    prog.exec_path = path;
    CHECK(c != NULL);
    const uint64_t p = 0x401000, insn = p + 64;
    uint64_t header[] = {4, insn};
    uint32_t code[] = {0x20, 0, 0x01000015, NR_getpid, 6, 0x50047, 6, 0x7fff0000};
    rl_vm_kernel_write(&lx.vm, p, header, sizeof header);
    rl_vm_kernel_write(&lx.vm, insn, code, sizeof code);
    CHECK_EQ(sys(c, 277, 7, 0, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, 277, 1, UINT32_MAX, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, 277, 0, 0, p, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, 277, 3, 0, p + 16, 0, 0, 0), 0);
    uint16_t sizes[3];
    CHECK(lx_get(sizes, p + 16, sizeof sizes));
    CHECK_EQ(sizes[0], 80);
    CHECK_EQ(sizes[1], 24);
    CHECK_EQ(sizes[2], 64);
    CHECK_EQ(sys(c, 277, 1, 0, 0, 0, 0, 0), -L_EFAULT);
    CHECK_EQ(sys(c, NR_prctl, L_PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0, 0), 0);
    CHECK(lx_put_u16(p, 0));
    CHECK_EQ(sys(c, 277, 1, 0, p, 0, 0, 0), -L_EINVAL);
    CHECK(lx_put_u16(p, 4));
    CHECK(lx_put_u32(insn + 4, 3));
    CHECK_EQ(sys(c, 277, 1, 0, p, 0, 0, 0), -L_EINVAL);
    CHECK(lx_put_u32(insn + 4, 0));
    CHECK_EQ(sys(c, 277, 1, 0, p, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_prctl, 21, 0, 0, 0, 0, 0), 2);
    CHECK(lx_put_u32(insn + 20, 0x50048));
    CHECK_EQ(sys(c, NR_getpid, 0, 0, 0, 0, 0, 0), -71);
    CHECK_EQ(sys(c, NR_gettid, 0, 0, 0, 0, 0, 0), lx_cur()->tid);
    CHECK_EQ(sys(c, NR_prctl, 22, 2, p, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_getpid, 0, 0, 0, 0, 0, 0), -72);
    CHECK(lx_put_u32(insn + 20, 0x7ff00000));
    CHECK_EQ(sys(c, NR_seccomp, 1, 0, p, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_getpid, 0, 0, 0, 0, 0, 0), -72);
    CHECK(lx_put_u32(insn + 12, UINT32_MAX));
    CHECK(lx_put_u32(insn + 20, 0x5ffff));
    CHECK_EQ(sys(c, NR_seccomp, 1, 0, p, 0, 0, 0), 0);
    CHECK_EQ(sys(c, UINT32_MAX, 0, 0, 0, 0, 0, 0), -4095);
    put_str(p + 128, "/proc/self/exe");
    CHECK_EQ(sys(c, NR_execve, p + 128, 1, 1, 0, 0, 0), -L_EFAULT);
    char state[512];
    size_t len = lx_filter_save(&lx_cur()->px, NULL);
    CHECK(len < sizeof state);
    CHECK_EQ(lx_filter_save(&lx_cur()->px, state), len);
    CHECK_EQ(strlen(state), len);
    lx_filter_drop(&lx_cur()->px);
    CHECK(lx_filter_restore(&lx_cur()->px, state));
    CHECK_EQ(sys(c, NR_getpid, 0, 0, 0, 0, 0, 0), -72);
    CHECK_EQ(sys(c, UINT32_MAX, 0, 0, 0, 0, 0, 0), -4095);
    lx_px other = {0};
    state[len - 1] = 0;
    CHECK(!lx_filter_restore(&other, state));
    CHECK(other.filter == NULL);
}


TEST(rseq_is_absent_from_the_syscalls_auxv_and_membarrier)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    CHECK_EQ(sys(c, NR_rseq, 0x401000, 32, 0, 0x53053053, 0, 0), -L_ENOSYS);
    CHECK_EQ(sys(c, NR_rseq, 0, 0, 1, 0, 0, 0), -L_ENOSYS);
    const uint64_t *pairs;
    size_t count = lx_auxv(&pairs);
    CHECK(count != 0);
    for (size_t i = 0; i < count; i++)
        CHECK(pairs[2 * i] != 27 && pairs[2 * i] != 28);
    int64_t mask = sys(c, 283, 0, 0, 0, 0, 0, 0);
    CHECK(mask >= 0);
    CHECK_EQ(mask & (128 | 256), 0);
}

TEST(futex2_matches_linux)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    const uint64_t word = 0x401000, vec = 0x401100, ts = 0x401200;
    uint64_t waits[] = {0, word, 130, 1, word + 4, 130};
    uint64_t zero[] = {0, 0};
    rl_vm_kernel_write(&lx.vm, vec, waits, sizeof waits);
    rl_vm_kernel_write(&lx.vm, ts, zero, sizeof zero);
    rl_vm_kernel_write(&lx.vm, word, zero, sizeof zero);
    CHECK_EQ(sys(c, 454, word, 1, 1, 130, 0, 0), 0);
    CHECK_EQ(sys(c, 454, word, 0, 1, 130, 0, 0), -22);
    CHECK_EQ(sys(c, 454, word, 1, 1, 0, 0, 0), -22);
    CHECK_EQ(sys(c, 454, word + 1, 1, 1, 2, 0, 0), -22);
    CHECK_EQ(sys(c, 454, 0, 1, 1, 130, 0, 0), 0);
    CHECK_EQ(sys(c, 454, 0, 1, 1, 2, 0, 0), -14);
    CHECK_EQ(sys(c, 454, word, 1ull << 32, 1, 2, 0, 0), -22);
    CHECK_EQ(sys(c, 455, word, 1, 1, 130, ts, 1), -11);
    CHECK_EQ(sys(c, 455, word, 0, 1, 130, ts, 1), -110);
    CHECK_EQ(sys(c, 455, word, 0, 0, 130, ts, 1), -22);
    CHECK_EQ(sys(c, 455, word, 1, 1, 130, 0, 3), -11);
    CHECK_EQ(sys(c, 455, word, 1, 1, 130, ts, 3), -22);
    CHECK_EQ(sys(c, 455, word, 1ull << 32, 1, 2, ts, 0), -22);
    CHECK_EQ(sys(c, 449, vec, 2, 0, ts, 1, 0), -11);
    CHECK_EQ(sys(c, 449, vec, 1, 0, ts, 1, 0), -110);
    CHECK_EQ(sys(c, 449, vec, 129, 0, ts, 1, 0), -22);
    CHECK_EQ(sys(c, 449, 0, 1, 0, ts, 1, 0), -22);
    CHECK_EQ(sys(c, 456, vec, 0, 1, 1, 0, 0), 0);
    CHECK_EQ(sys(c, 456, vec, 1, 1, 1, 0, 0), -22);
    CHECK_EQ(sys(c, 456, vec, 0, -1, 1, 0, 0), -22);
    waits[0] = 1;
    rl_vm_kernel_write(&lx.vm, vec, waits, sizeof waits);
    CHECK_EQ(sys(c, 456, vec, 0, 1, 1, 0, 0), -11);
    waits[5] |= 1ull << 32;
    rl_vm_kernel_write(&lx.vm, vec, waits, sizeof waits);
    CHECK_EQ(sys(c, 449, vec, 2, 0, ts, 1, 0), -22);
    CHECK_EQ(sys(c, 456, vec, 0, 1, 1, 0, 0), -22);
}

static void *futex2_wait_pair(void *arg)
{
    struct rl_thread *rt = rl_thread_alloc();
    lx_thread *t = calloc(1, sizeof *t);
    t->rt = rt;
    t->waker = hio_waker_new();
    rt->guest = t;
    rl_thread_bind(rt);
    const lx_futex_entry entries[] = {{0x401000, 0, 130}, {0x401004, 0, 130}};
    *(int64_t *)arg = lx_futex_waitv(entries, 2, 5000000000ll, 2);
    return NULL;
}

TEST(futex2_requeue_preserves_the_index_and_mask)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint64_t pair[] = {0, 0x401004, 130, 0, 0x401008, 130};
    uint64_t zero = 0;
    rl_vm_kernel_write(&lx.vm, 0x401000, &zero, sizeof zero);
    rl_vm_kernel_write(&lx.vm, 0x401100, pair, sizeof pair);
    pthread_t th;
    int64_t result = -1;
    CHECK_EQ(pthread_create(&th, NULL, futex2_wait_pair, &result), 0);
    int64_t moved = 0;
    for (int i = 0; !moved && i < 2000; i++) {
        moved = sys(c, 456, 0x401100, 0, 0, 1, 0, 0);
        if (!moved)
            rl_sleep_ns(1000000);
    }
    int64_t miss = sys(c, 454, 0x401008, 1, 1, 130, 0, 0);
    int64_t woke = sys(c, 454, 0x401008, 2, 1, 130, 0, 0);
    int duplicate = lx_futex_wake(0x401000, 1, ~0u);
    pthread_join(th, NULL);
    CHECK_EQ(moved, 1);
    CHECK_EQ(miss, 0);
    CHECK_EQ(woke, 1);
    CHECK_EQ(duplicate, 0);
    CHECK_EQ(result, 1);
}

static void *waiter_main(void *arg)
{
    int64_t *out = arg;
    struct rl_thread *rt = rl_thread_alloc();
    lx_thread *t = calloc(1, sizeof *t);
    t->rt = rt;
    t->waker = hio_waker_new();
    rt->guest = t;
    rl_thread_bind(rt);
    *out = lx_futex_wait(0x401000, 5, -1, ~0u);
    return NULL;
}

TEST(futex_wake_releases_a_waiter_and_a_changed_word_does_not_wait)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint32_t v = 5;
    rl_vm_kernel_write(&lx.vm, 0x401000, &v, 4);
    CHECK_EQ(lx_futex_wait(0x401000, 6, -1, ~0u), -L_EAGAIN);
    CHECK_EQ(lx_futex_wait(0x401000, 5, 1000000, ~0u), -L_ETIMEDOUT);
    pthread_t th;
    int64_t result = 1;
    CHECK_EQ(pthread_create(&th, NULL, waiter_main, &result), 0);
    int woke = 0;
    for (int i = 0; i < 2000 && !woke; i++) {
        woke = lx_futex_wake(0x401000, 1, ~0u);
        rl_sleep_ns(1000000);
    }
    pthread_join(th, NULL);
    CHECK_EQ(woke, 1);
    CHECK_EQ(result, 0);
    CHECK_EQ(lx_futex_wake(0x401000, 1, ~0u), 0);
}

#ifndef _WIN32
/** @brief Writes a file of the text at the host path. */
static void write_text(const char *path, const char *text)
{
    FILE *f = fopen(path, "w");
    if (f) {
        fputs(text, f);
        fclose(f);
    }
}

static volatile int g_holding;

static void *hold_big_main(void *arg)
{
    (void)arg;
    lx_mutex_lock(&lx_big);
    g_holding = 1;
    rl_sleep_ns(200000000);
    lx_mutex_unlock(&lx_big);
    return NULL;
}

/** @brief wait4 of pid from the test thread: the Linux status word, or -1. */
static int32_t wait_status(rl_ctx *c, int64_t pid)
{
    if (sys(c, NR_wait4, (uint64_t)pid, 0x401f00, 0, 0, 0, 0) != pid)
        return -1;
    int32_t st;
    memcpy(&st, rl_mem_base() + 0x401f00, 4);
    return st;
}

TEST(a_fork_waits_out_a_lock_another_thread_holds_and_the_child_has_one_thread)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    pthread_t th;
    g_holding = 0;
    CHECK_EQ(pthread_create(&th, NULL, hold_big_main, NULL), 0);
    while (!g_holding)
        rl_sleep_ns(1000000);
    uint64_t t0 = rl_clock_ns();
    int64_t pid = sys(c, NR_clone, L_SIGCHLD, 0, 0, 0, 0, 0);
    if (pid == 0) {
        bool ok = pthread_mutex_trylock(&lx_big.m) == 0 && lx.live == 1 && lx.threads && !lx.threads->next &&
                  lx.pid == hio_pid() && lx_cur()->tid == lx.pid;
        _exit(ok ? 0 : 1);
    }
    CHECK(pid > 0);
    CHECK(rl_clock_ns() - t0 >= 150000000ull);
    pthread_join(th, NULL);
    CHECK_EQ(wait_status(c, pid), 0);
    CHECK_EQ(sys(c, NR_wait4, (uint64_t)-1, 0, 1, 0, 0, 0), -L_ECHILD);
}

TEST(a_vfork_parent_stays_blocked_until_the_child_ends)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint64_t t0 = rl_clock_ns();
    int64_t pid = sys(c, NR_clone, 0x4000 | 0x100 | L_SIGCHLD, 0, 0, 0, 0, 0);
    if (pid == 0) {
        rl_sleep_ns(200000000);
        _exit(3);
    }
    CHECK(pid > 0);
    CHECK(rl_clock_ns() - t0 >= 150000000ull);
    CHECK_EQ(wait_status(c, pid), 3 << 8);
}

TEST(a_kill_reaches_a_forked_child_through_its_own_signal_thread)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    int64_t pid = sys(c, NR_clone, L_SIGCHLD, 0, 0, 0, 0, 0);
    if (pid == 0) {
        for (int i = 0; i < 5000 && !lx_signal_ready(); i++)
            rl_sleep_ns(1000000);
        if (lx_signal_ready() && lx_cur()->pending[L_SIGTERM].queued && lx_cur()->pending[L_SIGTERM].pid == hio_ppid())
            hio_die_by_signal(L_SIGTERM);
        _exit(9);
    }
    CHECK(pid > 0);
    rl_sleep_ns(50000000);
    CHECK_EQ(sys(c, NR_kill, (uint64_t)pid, L_SIGTERM, 0, 0, 0, 0), 0);
    CHECK_EQ(wait_status(c, pid), L_SIGTERM);
}

/** @brief A system call made with the signals in mask blocked, so a signal the helper thread queues meanwhile is not delivered at its return. */
static int64_t set_blocked_sys(rl_ctx *c, uint32_t nr, uint64_t mask, uint64_t a0, uint64_t a1)
{
    uint64_t saved = lx_cur()->blocked;
    lx_cur()->blocked |= mask;
    int64_t r = sys(c, nr, 0, a0, a1, 0, 0, 0);
    lx_cur()->blocked = saved;
    return r;
}

TEST(a_signal_queued_before_a_system_call_returns_is_held_while_it_is_blocked)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    lx.sig[L_SIGALRM].handler = 0x400000;
    int64_t it[4] = { 0, 1000, 0, 1000 };
    rl_vm_kernel_write(&lx.vm, 0x401000, it, sizeof it);
    CHECK_EQ(set_blocked_sys(c, NR_setitimer, 1ull << (L_SIGALRM - 1), 0x401000, 0), 0);
    uint64_t t0 = rl_clock_ns();
    while (!__atomic_load_n(&lx_cur()->pending[L_SIGALRM].queued, __ATOMIC_ACQUIRE) && rl_clock_ns() - t0 < 2000000000ull)
        rl_sleep_ns(1000000);
    CHECK(lx_cur()->pending[L_SIGALRM].queued);
    memset(it, 0, sizeof it);
    rl_vm_kernel_write(&lx.vm, 0x401000, it, sizeof it);
    CHECK_EQ(set_blocked_sys(c, NR_setitimer, 1ull << (L_SIGALRM - 1), 0x401000, 0x401100), 0);
    CHECK(lx_cur()->pending[L_SIGALRM].queued);
    lx_cur()->pending[L_SIGALRM].queued = false;
    lx.sig[L_SIGALRM].handler = 0;
}

static struct {
    rl_ctx *c;
    lx_thread *t;
    bool queued;
} g_disarm;

static void *disarm_main(void *arg)
{
    (void)arg;
    uint64_t a[6] = { 0, 0x401000, 0x401100, 0, 0, 0 };
    lx_timer_call(NR_setitimer)(g_disarm.c, rl_mem_base(), a);
    g_disarm.queued = lx_signal_queued_for(g_disarm.t, L_SIGALRM);
    return NULL;
}

TEST(a_timer_that_fired_has_queued_its_signal_when_setitimer_returns)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    g_disarm.c = c;
    g_disarm.t = lx_cur();
    lx_cur()->blocked |= 1ull << (L_SIGALRM - 1);
    int64_t once[4] = { 0, 0, 0, 1000 }, off[4] = { 0, 0, 0, 0 }, old[4];
    rl_vm_kernel_write(&lx.vm, 0x401f00, once, sizeof once);
    rl_vm_kernel_write(&lx.vm, 0x401000, off, sizeof off);
    uint64_t arm[6] = { 0, 0x401f00, 0, 0, 0, 0 };
    int tries = 0;
    /* Holding lx_big keeps the helper thread between the timer's firing and its signal. */
    do {
        lx_mutex_lock(&lx_big);
        CHECK_EQ(lx_timer_call(NR_setitimer)(c, rl_mem_base(), arm), 0);
        rl_sleep_ns(50000000);
        pthread_t th;
        CHECK_EQ(pthread_create(&th, NULL, disarm_main, NULL), 0);
        rl_sleep_ns(20000000);
        lx_mutex_unlock(&lx_big);
        pthread_join(th, NULL);
        memcpy(old, rl_mem_base() + 0x401100, sizeof old);
    } while ((old[2] || old[3]) && ++tries < 20);
    CHECK(tries < 20);
    CHECK(g_disarm.queued);
    int32_t head[3], from;
    uint32_t uid;
    CHECK_EQ(lx_signal_take(1ull << (L_SIGALRM - 1), head, &from, &uid), L_SIGALRM);
    lx_cur()->blocked &= ~(1ull << (L_SIGALRM - 1));
}

TEST(an_interval_timer_fires_on_time_and_interrupts_a_blocking_pipe_write)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    lx.sig[L_SIGALRM].handler = 0x400000;
    int64_t it[4] = { 0, 20000, 0, 20000 };
    rl_vm_kernel_write(&lx.vm, 0x401000, it, sizeof it);
    CHECK_EQ(set_blocked_sys(c, NR_setitimer, 1ull << (L_SIGALRM - 1), 0x401000, 0), 0);
    int fired = 0;
    uint64_t t0 = rl_clock_ns();
    while (rl_clock_ns() - t0 < 110000000ull) {
        if (__atomic_load_n(&lx_cur()->pending[L_SIGALRM].queued, __ATOMIC_ACQUIRE)) {
            lx_cur()->pending[L_SIGALRM].queued = false;
            fired++;
        }
        rl_sleep_ns(1000000);
    }
    CHECK(fired >= 3 && fired <= 6);
    memset(it, 0, sizeof it);
    rl_vm_kernel_write(&lx.vm, 0x401000, it, sizeof it);
    /* The timer runs while a call arms or disarms it: a SIGALRM landing before the call returns would run the handler (no code at
     * 0x400000), so each is made with it blocked, and a tick since the loop's last look is dropped before the next call. */
    CHECK_EQ(set_blocked_sys(c, NR_setitimer, 1ull << (L_SIGALRM - 1), 0x401000, 0x401100), 0);
    lx_cur()->pending[L_SIGALRM].queued = false;
    int64_t old[4];
    memcpy(old, rl_mem_base() + 0x401100, sizeof old);
    CHECK(old[1] == 20000 && old[2] == 0 && old[3] > 0 && old[3] <= 20000);
    CHECK_EQ(sys(c, NR_getitimer, 0, 0x401100, 0, 0, 0, 0), 0);
    memcpy(old, rl_mem_base() + 0x401100, sizeof old);
    CHECK(old[0] == 0 && old[1] == 0 && old[2] == 0 && old[3] == 0);

    CHECK_EQ(sys(c, NR_pipe2, 0x401000, 0, 0, 0, 0, 0), 0);
    int32_t fds[2];
    memcpy(fds, rl_mem_base() + 0x401000, 8);
    static uint8_t fill[61440];
    CHECK_EQ(hio_write(lx_host_fd(fds[1]), fill, sizeof fill), (int64_t)sizeof fill);
    int64_t once[4] = { 0, 0, 0, 50000 };
    rl_vm_kernel_write(&lx.vm, 0x401000, once, sizeof once);
    t0 = rl_clock_ns();
    CHECK_EQ(set_blocked_sys(c, NR_setitimer, 1ull << (L_SIGALRM - 1), 0x401000, 0), 0);
    uint64_t w[6] = { (uint64_t)fds[1], 0x401000, 8192, 0, 0, 0 };
    CHECK_EQ(lx_fs_call(NR_write)(c, rl_mem_base(), w), 4096);
    CHECK(rl_clock_ns() - t0 >= 40000000ull);
    CHECK(lx_cur()->pending[L_SIGALRM].queued);
    lx_cur()->pending[L_SIGALRM].queued = false;
    rl_vm_kernel_write(&lx.vm, 0x401f00, once, sizeof once);
    CHECK_EQ(set_blocked_sys(c, NR_setitimer, 1ull << (L_SIGALRM - 1), 0x401f00, 0), 0);
    CHECK_EQ(lx_fs_call(NR_write)(c, rl_mem_base(), w), -L_ERESTARTSYS);
    lx_cur()->pending[L_SIGALRM].queued = false;
    lx.sig[L_SIGALRM].handler = 0;
}

static int64_t net(rl_ctx *c, uint32_t nr, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5)
{
    uint64_t a[6] = { a0, a1, a2, a3, a4, a5 };
    return lx_net_call(nr)(c, rl_mem_base(), a);
}

TEST(a_unix_socketpair_carries_bytes_and_a_descriptor_and_poll_sees_it)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    const uint64_t m = 0x401000;
    CHECK_EQ(sys(c, NR_socketpair, 1, 1 | 02000000, 0, m, 0, 0), 0);
    int32_t sv[2];
    memcpy(sv, rl_mem_base() + m, 8);
    CHECK(lx.fds[sv[0]].cloexec);
    CHECK_EQ(sys(c, NR_pipe2, m, 0, 0, 0, 0, 0), 0);
    int32_t pp[2];
    memcpy(pp, rl_mem_base() + m, 8);
    put_str(m + 0x100, "pipe");
    CHECK_EQ(sys(c, NR_write, (uint64_t)pp[1], m + 0x100, 4, 0, 0, 0), 4);
    put_str(m + 0x200, "hello");
    uint64_t iov[2] = { m + 0x200, 5 };
    rl_vm_kernel_write(&lx.vm, m + 0x300, iov, sizeof iov);
    uint8_t ctl[24] = { 0 };
    uint64_t clen = 20;
    int32_t lt[3] = { 1, 1, pp[0] };
    memcpy(ctl, &clen, 8);
    memcpy(ctl + 8, lt, 12);
    rl_vm_kernel_write(&lx.vm, m + 0x400, ctl, sizeof ctl);
    uint64_t hdr[7] = { 0, 0, m + 0x300, 1, m + 0x400, 24, 0 };
    rl_vm_kernel_write(&lx.vm, m + 0x500, hdr, sizeof hdr);
    CHECK_EQ(sys(c, NR_sendmsg, (uint64_t)sv[0], m + 0x500, 0, 0, 0, 0), 5);
    struct { int32_t fd; int16_t ev, rev; } pf = { sv[1], L_POLLIN, 0 };
    rl_vm_kernel_write(&lx.vm, m + 0x600, &pf, sizeof pf);
    int64_t zero[2] = { 0, 0 };
    rl_vm_kernel_write(&lx.vm, m + 0x620, zero, sizeof zero);
    CHECK_EQ(sys(c, NR_ppoll, m + 0x600, 1, m + 0x620, 0, 8, 0), 1);
    memcpy(&pf, rl_mem_base() + m + 0x600, sizeof pf);
    CHECK(pf.rev & L_POLLIN);
    uint64_t riov[2] = { m + 0x700, 64 };
    rl_vm_kernel_write(&lx.vm, m + 0x300, riov, sizeof riov);
    memset(ctl, 0, sizeof ctl);
    rl_vm_kernel_write(&lx.vm, m + 0x400, ctl, sizeof ctl);
    uint64_t rhdr[7] = { 0, 0, m + 0x300, 1, m + 0x400, 24, 0 };
    rl_vm_kernel_write(&lx.vm, m + 0x500, rhdr, sizeof rhdr);
    CHECK_EQ(sys(c, NR_recvmsg, (uint64_t)sv[1], m + 0x500, 0x40000000, 0, 0, 0), 5);
    CHECK(memcmp(cstr(m + 0x700), "hello", 5) == 0);
    memcpy(rhdr, rl_mem_base() + m + 0x500, sizeof rhdr);
    CHECK(rhdr[5] >= 20);
    CHECK_EQ((uint32_t)rhdr[6], 0x40000000u);
    memcpy(lt, rl_mem_base() + m + 0x408, 12);
    CHECK(lt[0] == 1 && lt[1] == 1 && lt[2] > 2 && lt[2] != pp[0]);
    CHECK(lx.fds[lt[2]].cloexec);
    CHECK_EQ(sys(c, NR_read, (uint64_t)lt[2], m + 0x800, 16, 0, 0, 0), 4);
    CHECK(memcmp(cstr(m + 0x800), "pipe", 4) == 0);
    CHECK_EQ(sys(c, NR_socketpair, 1, 2, 0, m, 0, 0), 0);
    memcpy(sv, rl_mem_base() + m, 8);
    put_str(m + 0x100, "datagram");
    CHECK_EQ(sys(c, NR_sendto, (uint64_t)sv[0], m + 0x100, 8, 0, 0, 0), 8);
#if defined(__linux__)
    CHECK_EQ(sys(c, NR_recvfrom, (uint64_t)sv[1], m + 0x900, 4, 0x20, 0, 0), 8);
#else
    /* MSG_TRUNC as an input flag (the full length back) is Linux's: macOS gives the bytes read. */
    CHECK_EQ(sys(c, NR_recvfrom, (uint64_t)sv[1], m + 0x900, 4, 0x20, 0, 0), 4);
#endif
    CHECK(memcmp(cstr(m + 0x900), "data", 4) == 0);
}

#if defined(__linux__)
TEST(a_netlink_route_socket_binds_and_answers_a_link_dump)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    const uint64_t m = 0x401000;
    int64_t s = net(c, NR_socket, 16, 3 | 02000000, 0, 0, 0, 0);
    CHECK(s >= 3);
    uint8_t nl[12] = { 16, 0 };
    rl_vm_kernel_write(&lx.vm, m, nl, sizeof nl);
    CHECK_EQ(net(c, NR_bind, (uint64_t)s, m, 12, 0, 0, 0), 0);
    uint32_t len = 64;
    rl_vm_kernel_write(&lx.vm, m + 0x40, &len, 4);
    CHECK_EQ(net(c, NR_getsockname, (uint64_t)s, m + 0x20, m + 0x40, 0, 0, 0), 0);
    CHECK_EQ(rl_ld16(rl_mem_base(), m + 0x20), 16);
    CHECK_EQ(rl_ld32(rl_mem_base(), m + 0x40), 12u);
    const uint8_t rtm_getlink = 18, nlm_f_request = 0x01, nlm_f_dump_hi = 0x03;
    uint8_t req[32] = { 32, 0, 0, 0, rtm_getlink, 0, nlm_f_request, nlm_f_dump_hi };
    rl_vm_kernel_write(&lx.vm, m + 0x100, req, sizeof req);
    CHECK_EQ(net(c, NR_sendto, (uint64_t)s, m + 0x100, 32, 0, 0, 0), 32);
    int64_t n = net(c, NR_recvfrom, (uint64_t)s, m + 0x200, 0xc00, 0, 0, 0);
    CHECK(n >= 16);
    uint16_t type = rl_ld16(rl_mem_base(), m + 0x204);
    CHECK(type == 16 || type == 3);
    CHECK_EQ(sys(c, NR_close, (uint64_t)s, 0, 0, 0, 0, 0), 0);
}
#endif

TEST(tcp_over_loopback_connects_accepts_and_honors_options_timeouts_and_signals)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    const uint64_t m = 0x401000;
    int64_t ls = net(c, NR_socket, 2, 1, 0, 0, 0, 0);
    CHECK(ls >= 3);
    int32_t one = 1;
    rl_vm_kernel_write(&lx.vm, m, &one, 4);
    CHECK_EQ(net(c, NR_setsockopt, (uint64_t)ls, 1, 2, m, 4, 0), 0);
    uint8_t sin[16] = { 2, 0, 0, 0, 127, 0, 0, 1 };
    rl_vm_kernel_write(&lx.vm, m + 0x10, sin, sizeof sin);
    CHECK_EQ(net(c, NR_bind, (uint64_t)ls, m + 0x10, 16, 0, 0, 0), 0);
    CHECK_EQ(net(c, NR_listen, (uint64_t)ls, 4, 0, 0, 0, 0), 0);
    uint32_t len = 16;
    rl_vm_kernel_write(&lx.vm, m + 0x30, &len, 4);
    CHECK_EQ(net(c, NR_getsockname, (uint64_t)ls, m + 0x10, m + 0x30, 0, 0, 0), 0);
    memcpy(sin, rl_mem_base() + m + 0x10, 16);
    CHECK(sin[0] == 2 && sin[1] == 0 && (sin[2] || sin[3]) && sin[4] == 127);
    int64_t cs = net(c, NR_socket, 2, 1, 0, 0, 0, 0);
    CHECK_EQ(net(c, NR_connect, (uint64_t)cs, m + 0x10, 16, 0, 0, 0), 0);
    rl_vm_kernel_write(&lx.vm, m + 0x30, &len, 4);
    int64_t as = net(c, NR_accept4, (uint64_t)ls, m + 0x40, m + 0x30, 02000000, 0, 0);
    CHECK(as >= 3);
    CHECK(lx.fds[as].cloexec);
    uint8_t peer[16];
    memcpy(peer, rl_mem_base() + m + 0x40, 16);
    CHECK(peer[0] == 2 && peer[4] == 127);
    put_str(m + 0x100, "ping");
    CHECK_EQ(sys(c, NR_write, (uint64_t)cs, m + 0x100, 4, 0, 0, 0), 4);
    CHECK_EQ(net(c, NR_recvfrom, (uint64_t)as, m + 0x200, 64, 0, 0, 0), 4);
    CHECK(memcmp(cstr(m + 0x200), "ping", 4) == 0);
    len = 4;
    rl_vm_kernel_write(&lx.vm, m + 0x30, &len, 4);
    CHECK_EQ(net(c, NR_getsockopt, (uint64_t)as, 1, 3, m + 0x34, m + 0x30, 0), 0);
    int32_t type;
    memcpy(&type, rl_mem_base() + m + 0x34, 4);
    CHECK_EQ(type, 1);
    int64_t tv[2] = { 0, 50000 };
    rl_vm_kernel_write(&lx.vm, m + 0x50, tv, sizeof tv);
    CHECK_EQ(net(c, NR_setsockopt, (uint64_t)as, 1, 20, m + 0x50, 16, 0), 0);
    uint64_t t0 = rl_clock_ns();
    CHECK_EQ(net(c, NR_recvfrom, (uint64_t)as, m + 0x200, 64, 0, 0, 0), -L_EAGAIN);
    CHECK(rl_clock_ns() - t0 >= 40000000ull);
    memset(tv, 0, sizeof tv);
    rl_vm_kernel_write(&lx.vm, m + 0x50, tv, sizeof tv);
    CHECK_EQ(net(c, NR_setsockopt, (uint64_t)as, 1, 20, m + 0x50, 16, 0), 0);
    lx.sig[L_SIGALRM].handler = 0x400000;
    int64_t once[4] = { 0, 0, 0, 30000 };
    rl_vm_kernel_write(&lx.vm, m + 0x60, once, sizeof once);
    CHECK_EQ(sys(c, NR_setitimer, 0, m + 0x60, 0, 0, 0, 0), 0);
    CHECK_EQ(net(c, NR_recvfrom, (uint64_t)as, m + 0x200, 64, 0, 0, 0), -L_ERESTARTSYS);
    lx_cur()->pending[L_SIGALRM].queued = false;
    lx.sig[L_SIGALRM].handler = 0;
    CHECK_EQ(net(c, NR_shutdown, (uint64_t)cs, 1, 0, 0, 0, 0), 0);
    CHECK_EQ(net(c, NR_recvfrom, (uint64_t)as, m + 0x200, 64, 0, 0, 0), 0);
    CHECK_EQ(net(c, NR_bind, 0, m + 0x10, 16, 0, 0, 0) == -L_ENOTSOCK || net(c, NR_bind, 0, m + 0x10, 16, 0, 0, 0) == -L_EBADF, true);
}

TEST(fchmodat2_chown_xattrs_sendfile_and_pselect6)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    const uint64_t m = 0x401000;
    char dir[PATH_MAX], file[PATH_MAX + 16], link[PATH_MAX + 16];
    CHECK(t_mkdtemp(dir, sizeof dir, "relift-fsx-XXXXXX"));
    snprintf(file, sizeof file, "%s/fsx", dir);
    snprintf(link, sizeof link, "%s/link", dir);
    write_text(file, "sendfile body");
    CHECK_EQ(symlink(file, link), 0);
    put_str(m, link);
    CHECK_EQ(sys(c, NR_fchmodat2, (uint64_t)(int64_t)L_AT_FDCWD, m, 0600, 0x100, 0, 0), -L_ENOTSUP);
    CHECK_EQ(sys(c, NR_fchmodat2, (uint64_t)(int64_t)L_AT_FDCWD, m, 0640, 0, 0, 0), 0);
    struct stat hs;
    CHECK_EQ(stat(file, &hs), 0);
    CHECK_EQ(hs.st_mode & 0777, 0640);
    CHECK_EQ(sys(c, NR_fchownat, (uint64_t)(int64_t)L_AT_FDCWD, m, (uint64_t)-1, (uint64_t)-1, 0, 0), 0);
    put_str(m, file);
    put_str(m + 0x200, "user.relift");
    put_str(m + 0x300, "value");
    CHECK_EQ(sys(c, NR_setxattr, m, m + 0x200, 0, 65537, 0, 0), -L_E2BIG);
    CHECK_EQ(sys(c, NR_lsetxattr, m, m + 0x200, 0, 65537, 4, 0), -L_EINVAL);
    int64_t sr = sys(c, NR_setxattr, m, m + 0x200, m + 0x300, 5, 0, 0);
    CHECK(sr == 0 || sr == -L_ENOTSUP);
    if (sr == 0) {
        put_str(m + 0x400, "guarded");
        CHECK_EQ(sys(c, NR_getxattr, m, m + 0x200, m + 0x401, 4, 0, 0), -L_ERANGE);
        CHECK_EQ(sys(c, NR_listxattr, m, m + 0x401, 1, 0, 0, 0), -L_ERANGE);
        CHECK(memcmp(cstr(m + 0x400), "guarded", 8) == 0);
        CHECK_EQ(sys(c, NR_getxattr, m, m + 0x200, m + 0x400, 64, 0, 0), 5);
        CHECK(memcmp(cstr(m + 0x400), "value", 5) == 0);
        CHECK_EQ(sys(c, NR_getxattr, m, m + 0x200, 0, 0, 0, 0), 5);
        CHECK(sys(c, NR_listxattr, m, m + 0x400, 256, 0, 0, 0) >= 12);
        CHECK_EQ(sys(c, NR_removexattr, m, m + 0x200, 0, 0, 0, 0), 0);
        CHECK_EQ(sys(c, NR_getxattr, m, m + 0x200, m + 0x400, 64, 0, 0), -L_ENODATA);
    }
    int64_t in = sys(c, NR_openat, (uint64_t)(int64_t)L_AT_FDCWD, m, L_O_RDONLY, 0, 0, 0);
    CHECK(in >= 3);
    CHECK_EQ(sys(c, NR_pipe2, m + 0x500, 0, 0, 0, 0, 0), 0);
    int32_t pp[2];
    memcpy(pp, rl_mem_base() + m + 0x500, 8);
    int64_t off = 9;
    rl_vm_kernel_write(&lx.vm, m + 0x510, &off, 8);
    CHECK_EQ(sys(c, NR_sendfile, (uint64_t)pp[1], (uint64_t)in, m + 0x510, 100, 0, 0), 4);
    memcpy(&off, rl_mem_base() + m + 0x510, 8);
    CHECK_EQ(off, 13);
    uint64_t rset = 1ull << pp[0];
    rl_vm_kernel_write(&lx.vm, m + 0x600, &rset, 8);
    int64_t ts[2] = { 1, 0 };
    rl_vm_kernel_write(&lx.vm, m + 0x620, ts, sizeof ts);
    CHECK_EQ(sys(c, NR_pselect6, (uint64_t)pp[0] + 1, m + 0x600, 0, 0, m + 0x620, 0), 1);
    CHECK_EQ(sys(c, NR_read, (uint64_t)pp[0], m + 0x700, 16, 0, 0, 0), 4);
    CHECK(memcmp(cstr(m + 0x700), "body", 4) == 0);
    rl_vm_kernel_write(&lx.vm, m + 0x600, &rset, 8);
    ts[0] = 0;
    ts[1] = 20000000;
    rl_vm_kernel_write(&lx.vm, m + 0x620, ts, sizeof ts);
    CHECK_EQ(sys(c, NR_pselect6, (uint64_t)pp[0] + 1, m + 0x600, 0, 0, m + 0x620, 0), 0);
    unlink(link);
    unlink(file);
    rmdir(dir);
}

TEST(a_child_a_fatal_signal_ends_dies_by_it_quickly_and_without_a_core_dump)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint64_t t0 = rl_clock_ns();
    int64_t pid = sys(c, NR_clone, L_SIGCHLD, 0, 0, 0, 0, 0);
    if (pid == 0) {
        hio_die_by_signal(L_SIGABRT);
        _exit(9);
    }
    CHECK(pid > 0);
    CHECK_EQ(wait_status(c, pid), L_SIGABRT);
    CHECK(rl_clock_ns() - t0 < 2000000000ull);
}

TEST(record_locks_conflict_between_processes_and_flock_too)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    const uint64_t m = 0x401000;
    char dir[PATH_MAX], file[PATH_MAX + 16];
    CHECK(t_mkdtemp(dir, sizeof dir, "relift-lock-XXXXXX"));
    snprintf(file, sizeof file, "%s/lock", dir);
    write_text(file, "x");
    put_str(m, file);
    int64_t fd = sys(c, NR_openat, (uint64_t)(int64_t)L_AT_FDCWD, m, 2, 0, 0, 0);
    CHECK(fd >= 3);
    uint8_t fl[32] = { 0 };
    int16_t wr = 1;
    memcpy(fl, &wr, 2);
    rl_vm_kernel_write(&lx.vm, m + 0x200, fl, sizeof fl);
    CHECK_EQ(sys(c, NR_fcntl, (uint64_t)fd, 6, m + 0x200, 0, 0, 0), 0);
#if defined(__linux__)
    /* On macOS a flock and a record lock of one process conflict, as the host's locks are one kind there. */
    CHECK_EQ(sys(c, NR_flock, (uint64_t)fd, 2 | 4, 0, 0, 0, 0), 0);
#endif
    int64_t pid = sys(c, NR_clone, L_SIGCHLD, 0, 0, 0, 0, 0);
    if (pid == 0) {
        int h = open(file, O_RDWR);
        int16_t t = 1, w = 0;
        int64_t s = 0, l = 0;
        int32_t holder = 0;
        bool held = hio_lock(h, false, false, &t, w, &s, &l, &holder) == -L_EAGAIN;
        t = 1;
        bool seen = hio_lock(h, true, false, &t, w, &s, &l, &holder) == 0 && t == 1 && holder == (int32_t)hio_ppid();
#if defined(__linux__)
        bool flocked = hio_flock(h, 2) == -L_EAGAIN;
#else
        bool flocked = true;
#endif
        _exit(held && seen && flocked ? 0 : 1);
    }
    CHECK(pid > 0);
    CHECK_EQ(wait_status(c, pid), 0);
    sys(c, NR_close, (uint64_t)fd, 0, 0, 0, 0, 0);
    unlink(file);
    rmdir(dir);
}

/** @brief Opens a guest path read-only and reads it whole into out; the length or -1. */
static int64_t read_guest_file(rl_ctx *c, const char *path, char *out, size_t cap)
{
    put_str(0x401000, path);
    int64_t fd = sys(c, NR_openat, (uint64_t)(int64_t)L_AT_FDCWD, 0x401000, L_O_RDONLY, 0, 0, 0);
    if (fd < 0)
        return -1;
    int64_t n = sys(c, NR_read, (uint64_t)fd, 0x402000, cap - 1, 0, 0, 0);
    sys(c, NR_close, (uint64_t)fd, 0, 0, 0, 0, 0);
    if (n < 0)
        return -1;
    memcpy(out, rl_mem_base() + 0x402000, (size_t)n);
    out[n] = 0;
    return n;
}

TEST(proc_stat_and_status_count_the_programs_threads_not_the_runtimes)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    pthread_t th;
    g_holding = 0;
    CHECK_EQ(pthread_create(&th, NULL, hold_big_main, NULL), 0);
    while (!g_holding)
        rl_sleep_ns(1000000);
    pthread_join(th, NULL);
#if !defined(__linux__)
    return; /* the host has no /proc to count threads in */
#endif
    char buf[4096];
    CHECK(read_guest_file(c, "/proc/self/stat", buf, sizeof buf) > 0);
    char *p = strrchr(buf, ')');
    CHECK(p != NULL);
    int field = 2;
    for (; p && field < 20; field++)
        p = strchr(p + 1, ' ');
    CHECK(p != NULL);
    CHECK_EQ(atoi(p + 1), lx.live);
    char path[64];
    snprintf(path, sizeof path, "/proc/%d/status", (int)lx.pid);
    CHECK(read_guest_file(c, path, buf, sizeof buf) > 0);
    char *t = strstr(buf, "\nThreads:");
    CHECK(t != NULL);
    CHECK_EQ(atoi(t + 9), lx.live);
}

TEST(memfd_seals_ids_and_priority)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    const uint64_t m = 0x401000;
    put_str(m, "region");
    int64_t fd = sys(c, NR_memfd_create, m, 1 | 2, 0, 0, 0, 0);
    CHECK(fd >= 3);
    CHECK(lx.fds[fd].cloexec);
    put_str(m + 0x100, "shared bytes");
    CHECK_EQ(sys(c, NR_write, (uint64_t)fd, m + 0x100, 12, 0, 0, 0), 12);
#if defined(__linux__)
    CHECK_EQ(sys(c, NR_fcntl, (uint64_t)fd, 1033, 0x8 /* F_SEAL_WRITE */ | 0x2 /* F_SEAL_SHRINK */, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_fcntl, (uint64_t)fd, 1034, 0, 0, 0, 0), 0xa);
    CHECK_EQ(sys(c, NR_write, (uint64_t)fd, m + 0x100, 1, 0, 0, 0), -L_EPERM);
#endif
    CHECK_EQ(sys(c, NR_pread64, (uint64_t)fd, m + 0x200, 12, 0, 0, 0), 12);
    CHECK(memcmp(cstr(m + 0x200), "shared bytes", 12) == 0);
    CHECK_EQ(sys(c, NR_memfd_create, m, 4, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_getresuid, m, m + 4, m + 8, 0, 0, 0), 0);
    uint32_t ids[3];
    memcpy(ids, rl_mem_base() + m, sizeof ids);
    CHECK(ids[0] == hio_uid() && ids[1] == ids[0] && ids[2] == ids[0]);
    int64_t priority = sys(c, NR_getpriority, 0, 0, 0, 0, 0, 0);
    CHECK(priority >= 1 && priority <= 40);
    int64_t inherited_nice = 20 - priority;
    int64_t requested = inherited_nice < 5 ? 5 : inherited_nice + 1;
    int64_t expected_nice = requested <= 19 ? requested : 19;
    CHECK_EQ(sys(c, NR_setpriority, 0, 0, (uint64_t)requested, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_getpriority, 0, 0, 0, 0, 0, 0), 20 - expected_nice);
    CHECK_EQ(sys(c, NR_sched_getscheduler, 0, 0, 0, 0, 0, 0), 0);
    uint64_t mask = 1;
    rl_vm_kernel_write(&lx.vm, m, &mask, 8);
    CHECK_EQ(sys(c, NR_sched_setaffinity, 0, 8, m, 0, 0, 0), 0);
}

TEST(shared_mappings_reach_the_file_and_a_forked_child)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    const uint64_t m = 0x401000;
    /* A shared mapping is whole host pages (RELIFT_HOST_PAGE=16384 simulates a larger host page than the guest's). */
    const uint64_t hp = lx.vm.host_page > 4096 ? lx.vm.host_page : 4096;
    put_str(m, "shm");
    int64_t fd = sys(c, NR_memfd_create, m, 1, 0, 0, 0, 0);
    CHECK(fd >= 3);
    CHECK_EQ(sys(c, NR_ftruncate, (uint64_t)fd, 2 * hp, 0, 0, 0, 0), 0);
    int64_t at = sys(c, NR_mmap, 0, 2 * hp, L_PROT_READ | L_PROT_WRITE, L_MAP_SHARED, (uint64_t)fd, 0);
    CHECK(at > 0);
    memcpy(rl_mem_base() + at + hp, "written through the map", 23);
    CHECK_EQ(sys(c, NR_pread64, (uint64_t)fd, m + 0x100, 23, hp, 0, 0), 23);
    CHECK(memcmp(cstr(m + 0x100), "written through the map", 23) == 0);
    int64_t anon = sys(c, NR_mmap, 0, hp, L_PROT_READ | L_PROT_WRITE, L_MAP_SHARED | L_MAP_ANONYMOUS, (uint64_t)-1, 0);
    int64_t priv = sys(c, NR_mmap, 0, hp, L_PROT_READ | L_PROT_WRITE, L_MAP_PRIVATE | L_MAP_ANONYMOUS, (uint64_t)-1, 0);
    CHECK(anon > 0 && priv > 0);
    int64_t pid = sys(c, NR_clone, L_SIGCHLD, 0, 0, 0, 0, 0);
    if (pid == 0) {
        memcpy(rl_mem_base() + anon, "child", 5);
        memcpy(rl_mem_base() + priv, "child", 5);
        memcpy(rl_mem_base() + at, "file", 4);
        _exit(0);
    }
    CHECK(pid > 0);
    CHECK_EQ(wait_status(c, pid), 0);
    CHECK(memcmp(rl_mem_base() + anon, "child", 5) == 0);
    CHECK(memcmp(rl_mem_base() + priv, "child", 5) != 0);
    CHECK(memcmp(rl_mem_base() + at, "file", 4) == 0);
    CHECK_EQ(sys(c, NR_munmap, (uint64_t)at, 2 * hp, 0, 0, 0, 0), 0);
    put_str(m, "/proc/self/exe");
    int64_t ro = sys(c, NR_openat, (uint64_t)(int64_t)L_AT_FDCWD, m, L_O_RDONLY, 0, 0, 0);
    if (ro >= 0)
        CHECK_EQ(sys(c, NR_mmap, 0, 4096, L_PROT_READ | L_PROT_WRITE, L_MAP_SHARED, (uint64_t)ro, 0), -L_EACCES);
}

TEST(execveat_checks_the_name_before_resolving_the_directory)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint64_t name = 0x401000;
    put_str(name, "");
    CHECK_EQ(sys(c, 281, -1, 0, 0, 0, 1, 0), -L_EINVAL);
    CHECK_EQ(sys(c, 281, -1, 0, 0, 0, L_AT_EMPTY_PATH, 0), -L_EFAULT);
    CHECK_EQ(sys(c, 281, -1, name, 0, 0, 1, 0), -L_EINVAL);
    CHECK_EQ(sys(c, 281, -1, name, 0, 0, 0, 0), -L_ENOENT);
    CHECK_EQ(sys(c, 281, -1, name, 0, 0, L_AT_EMPTY_PATH, 0), -L_EBADF);
    CHECK_EQ(sys(c, 281, L_AT_FDCWD, name, 0, 0, L_AT_EMPTY_PATH, 0), -L_EACCES);
    put_str(name, "probe");
    CHECK_EQ(sys(c, 281, -1, name, 0, 0, 0, 0), -L_EBADF);
    CHECK_EQ(sys(c, 281, -1, name, 0, 0, 1, 0), -L_EINVAL);
    put_str(name, "/proc/self/exe");
    CHECK_EQ(sys(c, 281, -1, name, 0, 0, L_AT_SYMLINK_NOFOLLOW, 0), -L_ELOOP);
    put_str(name, ".");
    int64_t dir = sys(c, NR_openat, L_AT_FDCWD, name, L_O_RDONLY, 0, 0, 0);
    CHECK(dir >= 0);
    CHECK_EQ(sys(c, 281, dir, name, 0, 0, 0, 0), -L_EACCES);
    put_str(name, "");
    CHECK_EQ(sys(c, 281, dir, name, 0, 0, L_AT_EMPTY_PATH, 0), -L_EACCES);
    put_str(name, "missing-execveat-example");
    CHECK_EQ(sys(c, 281, dir, name, 0, 0, 0, 0), -L_ENOENT);
    CHECK_EQ(sys(c, NR_close, dir, 0, 0, 0, 0, 0), 0);
}

TEST(execve_of_another_program_finds_nothing)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    put_str(0x401000, "/bin/sh");
    CHECK_EQ(sys(c, NR_execve, 0x401000, 0, 0, 0, 0, 0), -L_ENOENT);
}
#endif

static void *kick_main(void *arg)
{
    lx_thread *t = arg;
    rl_sleep_ns(20000000);
    uint64_t one = 1;
    (void)one;
    t->pending[L_SIGUSR1] = (lx_pending_sig){ .queued = true };
    lx_thread_kick(t);
    return NULL;
}

TEST(raw_ppoll_writes_zero_on_expiry_and_preserves_invalid_and_sticky_timeouts)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint64_t addr = 0x401000;
    l_timespec ts;
    CHECK(lx_put_timespec(addr, 0, 1000000));
    CHECK_EQ(sys(c, NR_ppoll, 0, 0, addr, 0, 8, 0), 0);
    CHECK(lx_get_timespec(addr, &ts));
    CHECK_EQ(ts.sec, 0);
    CHECK_EQ(ts.nsec, 0);
    CHECK(lx_put_timespec(addr, 0, 1000000000));
    CHECK_EQ(sys(c, NR_ppoll, 0, 0, addr, 0, 8, 0), -L_EINVAL);
    CHECK(lx_get_timespec(addr, &ts));
    CHECK_EQ(ts.nsec, 1000000000);
    CHECK_EQ(sys(c, NR_personality, 0x4000000, 0, 0, 0, 0, 0), 0);
    CHECK(lx_put_timespec(addr, 0, 1000000));
    CHECK_EQ(sys(c, NR_ppoll, 0, 0, addr, 0, 8, 0), 0);
    CHECK(lx_get_timespec(addr, &ts));
    CHECK_EQ(ts.nsec, 1000000);
    CHECK_EQ(sys(c, NR_personality, 0, 0, 0, 0, 0, 0), 0x4000000);
}

TEST(raw_ppoll_returns_the_unused_timeout_on_readiness)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    struct { int32_t fd; int16_t ev, rev; } pf = { LX_MAX_FDS, L_POLLIN, 0 };
    CHECK(lx_put(0x401000, &pf, sizeof pf));
    CHECK(lx_put_timespec(0x401010, 10000000000ll, 0));
    CHECK_EQ(sys(c, NR_ppoll, 0x401000, 1, 0x401010, 0, 8, 0), 1);
    l_timespec ts;
    CHECK(lx_get_timespec(0x401010, &ts));
    CHECK(ts.sec > 9999999990ll && ts.sec < 10000000000ll);
    CHECK(ts.nsec >= 0 && ts.nsec < 1000000000);
    CHECK_EQ(sys(c, NR_mprotect, 0x401000, L_PAGE, L_PROT_READ, 0, 0, 0), 0);
    CHECK(lx_put(0x402000, &pf, sizeof pf));
    CHECK_EQ(sys(c, NR_ppoll, 0x402000, 1, 0x401010, 0, 8, 0), 1);
}

TEST(raw_ppoll_charges_the_interrupted_wait_before_restart)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint64_t act[4] = { 0x400000, 0, 0, 0 };
    rl_vm_kernel_write(&lx.vm, 0x401040, act, sizeof act);
    CHECK_EQ(sys(c, NR_rt_sigaction, L_SIGUSR1, 0x401040, 0, 8, 0, 0), 0);
    uint64_t args[6] = { 0, 0, 0x401000, 0, 8, 0 };
    CHECK(lx_put_timespec(args[2], 5, 0));
    pthread_t th;
    CHECK_EQ(pthread_create(&th, NULL, kick_main, lx_cur()), 0);
    int64_t rc = lx_fs_call(NR_ppoll)(c, rl_mem_base(), args);
    pthread_join(th, NULL);
    lx_cur()->pending[L_SIGUSR1].queued = false;
    CHECK_EQ(rc, -L_ERESTARTNOHAND);
    l_timespec ts;
    CHECK(lx_get_timespec(args[2], &ts));
    CHECK(ts.sec > 0 && ts.sec < 5);
    CHECK(ts.nsec >= 0 && ts.nsec < 1000000000);
}

TEST(a_signal_interrupts_a_blocking_pipe_read_and_a_sleep)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint64_t act[4] = { 0x400000, 0, 0, 0 };
    rl_vm_kernel_write(&lx.vm, 0x401040, act, sizeof act);
    CHECK_EQ(sys(c, NR_rt_sigaction, L_SIGUSR1, 0x401040, 0, 8, 0, 0), 0);
    CHECK_EQ(sys(c, NR_pipe2, 0x401000, 0, 0, 0, 0, 0), 0);
    int32_t fds[2];
    memcpy(fds, rl_mem_base() + 0x401000, 8);
    pthread_t th;
    CHECK_EQ(pthread_create(&th, NULL, kick_main, lx_cur()), 0);
    uint64_t t0 = rl_clock_ns();
    CHECK_EQ(lx_wait(lx_host_fd(fds[0]), L_POLLIN, 5000000000ll), -L_EINTR);
    CHECK(rl_clock_ns() - t0 < 2000000000ull);
    pthread_join(th, NULL);
    lx_cur()->pending[L_SIGUSR1].queued = false;
    CHECK_EQ(lx_wait(-1, 0, 1000000), 0);
    put_str(0x401100, "x");
    CHECK_EQ(sys(c, NR_write, (uint64_t)fds[1], 0x401100, 1, 0, 0, 0), 1);
    CHECK_EQ(lx_wait(lx_host_fd(fds[0]), L_POLLIN, 1000000000ll), L_POLLIN);
}

#if defined(__linux__)
typedef struct pipe_close {
    int reader, writer, guest;
    bool retained;
} pipe_close;

static void *close_while_pipe_write_pending(void *arg)
{
    pipe_close *p = arg;
    uint8_t data[4096];
    if (hio_poll(p->reader, L_POLLIN, 5000000000ll) > 0) {
        lx_fd_close(p->guest);
        p->retained = hio_get_status_flags(p->writer) >= 0;
        hio_read(p->reader, data, sizeof data);
    }
    return NULL;
}

TEST(inflight_pipe_write_survives_guest_close)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    CHECK_EQ(sys(c, NR_pipe2, 0x401000, 0, 0, 0, 0, 0), 0);
    int32_t fds[2];
    memcpy(fds, rl_mem_base() + 0x401000, sizeof fds);
    pipe_close p = { lx_host_fd(fds[0]), lx_host_fd(fds[1]), fds[1], false };
    CHECK_EQ(fcntl(p.writer, F_SETPIPE_SZ, 4096), 4096);
    pthread_t worker;
    CHECK_EQ(pthread_create(&worker, NULL, close_while_pipe_write_pending, &p), 0);
    int64_t result = sys(c, NR_write, fds[1], 0x401000, 8192, 0, 0, 0);
    CHECK_EQ(pthread_join(worker, NULL), 0);
    CHECK(p.retained);
    CHECK_EQ(result, 8192);
    CHECK_EQ(lx_host_fd(p.guest), -1);
    CHECK_EQ(hio_get_status_flags(p.writer), -L_EBADF);
    lx_fd_close(fds[0]);
}

TEST(inotify_reports_a_file_made_in_a_watched_directory)
{
    char dir[PATH_MAX], p[PATH_MAX + 16];
    CHECK(t_mkdtemp(dir, sizeof dir, "relift-lxino-XXXXXX"));
    rl_ctx *c = boot();
    CHECK(c != NULL);
    const uint64_t at = 0x401000, buf = 0x401800;
    CHECK_EQ(sys(c, NR_inotify_init1, 0x1234, 0, 0, 0, 0, 0), -L_EINVAL);
    int64_t fd = sys(c, NR_inotify_init1, 04000, 0, 0, 0, 0, 0);
    CHECK(fd >= 3);
    put_str(at, dir);
    int64_t wd = sys(c, NR_inotify_add_watch, (uint64_t)fd, at, 0x100, 0, 0, 0);
    CHECK(wd >= 1);
    CHECK_EQ(sys(c, NR_read, (uint64_t)fd, buf, 256, 0, 0, 0), -L_EAGAIN);
    snprintf(p, sizeof p, "%s/made", dir);
    write_text(p, "x");
    int64_t n = sys(c, NR_read, (uint64_t)fd, buf, 256, 0, 0, 0);
    CHECK(n >= 16 + 5);
    CHECK_EQ((int64_t)rl_ld32(rl_mem_base(), buf), wd);
    CHECK_EQ(rl_ld32(rl_mem_base(), buf + 4), 0x100u);
    CHECK(strcmp(cstr(buf + 16), "made") == 0);
    CHECK_EQ(sys(c, NR_inotify_rm_watch, (uint64_t)fd, (uint64_t)wd, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_inotify_rm_watch, (uint64_t)fd, (uint64_t)wd, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_inotify_add_watch, 77, at, 0x100, 0, 0, 0), -L_EBADF);
    CHECK_EQ(sys(c, NR_close, (uint64_t)fd, 0, 0, 0, 0, 0), 0);
    unlink(p);
    rmdir(dir);
}
#endif

#ifndef _WIN32
TEST(a_guest_root_holds_the_programs_paths_and_the_kernel_views_stay_the_hosts)
{
    char cwd[PATH_MAX], root[PATH_MAX], p[PATH_MAX + 32];
    CHECK(getcwd(cwd, sizeof cwd) != NULL);
    CHECK(t_mkdtemp(root, sizeof root, "relift-lxroot-XXXXXX"));
    snprintf(p, sizeof p, "%s/usr", root);
    mkdir(p, 0755);
    snprintf(p, sizeof p, "%s/usr/lib", root);
    mkdir(p, 0755);
    snprintf(p, sizeof p, "%s/usr/lib/real", root);
    write_text(p, "guest file\n");
    snprintf(p, sizeof p, "%s/usr/lib/abs", root);
    CHECK_EQ(symlink("/usr/lib/real", p), 0);
    snprintf(p, sizeof p, "%s/lib", root);
    CHECK_EQ(symlink("usr/lib", p), 0);
    snprintf(p, sizeof p, "%s/proc", root);
    mkdir(p, 0755);
    snprintf(p, sizeof p, "%s/usr/lib/gconv", root);
    mkdir(p, 0755);
    snprintf(p, sizeof p, "%s/usr/lib/gconv/other", root);
    write_text(p, "real\n");
    prog.root = root;
    rl_ctx *c = boot();
    CHECK(c != NULL);
    const uint64_t at = 0x401000, buf = 0x401800;
    put_str(at, "/lib/abs");
    int64_t fd = sys(c, NR_openat, (uint64_t)(int64_t)L_AT_FDCWD, at, L_O_RDONLY, 0, 0, 0);
    CHECK(fd >= 3);
    CHECK_EQ(sys(c, NR_read, (uint64_t)fd, buf, 64, 0, 0, 0), 11);
    CHECK(memcmp(cstr(buf), "guest file\n", 11) == 0);
    CHECK_EQ(sys(c, NR_close, (uint64_t)fd, 0, 0, 0, 0, 0), 0);
    put_str(at, "/lib/gconv/other");
    fd = sys(c, NR_openat, (uint64_t)(int64_t)L_AT_FDCWD, at, L_O_RDONLY, 0, 0, 0);
    CHECK(fd >= 3);
    CHECK_EQ(sys(c, NR_read, (uint64_t)fd, buf, 64, 0, 0, 0), 5);
    CHECK_EQ(sys(c, NR_close, (uint64_t)fd, 0, 0, 0, 0, 0), 0);
    put_str(at, "/lib/gconv/conf");
    fd = sys(c, NR_openat, (uint64_t)(int64_t)L_AT_FDCWD, at, L_O_RDONLY, 0, 0, 0);
    CHECK(fd >= 3);
    CHECK(lx_virt_fd((int)fd) != NULL);
    CHECK_EQ(sys(c, NR_close, (uint64_t)fd, 0, 0, 0, 0, 0), 0);
    lx.dynamic = true;
    put_str(at, "/usr/lib/py/mod.cpython-313-aarch64-linux-gnu.so");
    CHECK_EQ(sys(c, NR_newfstatat, (uint64_t)(int64_t)L_AT_FDCWD, at, buf, 0, 0, 0), -L_ENOENT);
    CHECK_EQ(sys(c, NR_openat, (uint64_t)(int64_t)L_AT_FDCWD, at, L_O_RDONLY, 0, 0, 0), -L_ENOENT);
    lx.dynamic = false;
    put_str(at, "/usr/lib/absent");
    CHECK_EQ(sys(c, NR_openat, (uint64_t)(int64_t)L_AT_FDCWD, at, L_O_RDONLY, 0, 0, 0), -L_ENOENT);
#if defined(__linux__)
    put_str(at, "/proc/self/status");
    fd = sys(c, NR_openat, (uint64_t)(int64_t)L_AT_FDCWD, at, L_O_RDONLY, 0, 0, 0);
    CHECK(fd >= 3);
    CHECK_EQ(sys(c, NR_close, (uint64_t)fd, 0, 0, 0, 0, 0), 0);
#endif
    put_str(at, cwd);
    CHECK_EQ(sys(c, NR_newfstatat, (uint64_t)(int64_t)L_AT_FDCWD, at, buf, 0, 0, 0), 0);
    put_str(at, "/lib");
    CHECK_EQ(sys(c, NR_chdir, at, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_getcwd, buf, 256, 0, 0, 0, 0), 9);
    CHECK(strcmp(cstr(buf), "/usr/lib") == 0);
#if defined(__linux__)
    put_str(at, "/proc/self/cwd");
    CHECK_EQ(sys(c, NR_readlinkat, (uint64_t)(int64_t)L_AT_FDCWD, at, buf, 256, 0, 0), 8);
    CHECK(memcmp(cstr(buf), "/usr/lib", 8) == 0);
    put_str(at, "/proc/self/exe");
    CHECK_EQ(sys(c, NR_readlinkat, (uint64_t)(int64_t)L_AT_FDCWD, at, buf, 256, 0, 0), 9);
    CHECK(memcmp(cstr(buf), "/bin/prog", 9) == 0);
#endif
    put_str(at, "abs");
    CHECK_EQ(sys(c, NR_readlinkat, (uint64_t)(int64_t)L_AT_FDCWD, at, buf, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_readlinkat, 0, 0, 0, UINT32_MAX, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_readlinkat, (uint64_t)(int64_t)L_AT_FDCWD, at, buf, 256, 0, 0), 13);
    CHECK(memcmp(cstr(buf), "/usr/lib/real", 13) == 0);
    put_str(at, "/usr/lib/made");
    put_str(at + 0x100, "/usr/lib/real");
    CHECK_EQ(sys(c, NR_symlinkat, at + 0x100, (uint64_t)(int64_t)L_AT_FDCWD, at, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_readlinkat, (uint64_t)(int64_t)L_AT_FDCWD, at, buf, 256, 0, 0), 13);
    put_str(at + 0x100, "/usr/lib/hard");
    CHECK_EQ(sys(c, NR_linkat, (uint64_t)(int64_t)L_AT_FDCWD, at, (uint64_t)(int64_t)L_AT_FDCWD, at + 0x100, 0x400, 0), 0);
    put_str(at + 0x200, "/usr/lib/fifo");
    CHECK_EQ(sys(c, NR_mknodat, (uint64_t)(int64_t)L_AT_FDCWD, at + 0x200, L_S_IFIFO | 0600, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_newfstatat, (uint64_t)(int64_t)L_AT_FDCWD, at + 0x200, buf, 0, 0, 0), 0);
    l_stat st;
    memcpy(&st, cstr(buf), sizeof st);
    CHECK_EQ(st.st_mode & L_S_IFMT, L_S_IFIFO);
    CHECK_EQ(sys(c, NR_mknodat, (uint64_t)(int64_t)L_AT_FDCWD, at + 0x200, 0020000 | 0600, 0, 0, 0), -L_EEXIST);
    CHECK_EQ(sys(c, NR_mknodat, (uint64_t)(int64_t)L_AT_FDCWD, at + 0x200, L_S_IFDIR | 0600, 0, 0, 0), -L_EPERM);
    CHECK_EQ(sys(c, NR_mknodat, (uint64_t)(int64_t)L_AT_FDCWD, at + 0x200, 0110000 | 0600, 0, 0, 0), -L_EINVAL);
    if (getuid() != 0) {
        put_str(at + 0x300, "/usr/lib/null");
        CHECK_EQ(sys(c, NR_mknodat, (uint64_t)(int64_t)L_AT_FDCWD, at + 0x300, L_S_IFCHR | 0600, 0x103, 0, 0), -L_EPERM);
    }
    CHECK_EQ(sys(c, NR_statfs, at, buf, 0, 0, 0, 0), 0);
    l_statfs sf;
    memcpy(&sf, cstr(buf), sizeof sf);
    CHECK(sf.f_bsize > 0 && sf.f_blocks > 0);
    for (const char *n = "made\0hard\0fifo\0"; *n; n += strlen(n) + 1) {
        snprintf(p, sizeof p, "%s/usr/lib/%s", root, n);
        CHECK_EQ(access(p, F_OK) == 0 || n[0] == 'm', true);
        unlink(p);
    }
    CHECK_EQ(chdir(cwd), 0);
    prog.root = NULL;
    snprintf(p, sizeof p, "%s/usr/lib/abs", root);
    unlink(p);
    snprintf(p, sizeof p, "%s/usr/lib/real", root);
    unlink(p);
    snprintf(p, sizeof p, "%s/usr/lib/gconv/other", root);
    unlink(p);
    snprintf(p, sizeof p, "%s/usr/lib/gconv", root);
    rmdir(p);
    snprintf(p, sizeof p, "%s/lib", root);
    unlink(p);
    snprintf(p, sizeof p, "%s/usr/lib", root);
    rmdir(p);
    snprintf(p, sizeof p, "%s/usr", root);
    rmdir(p);
    snprintf(p, sizeof p, "%s/proc", root);
    rmdir(p);
    rmdir(root);
}
#endif

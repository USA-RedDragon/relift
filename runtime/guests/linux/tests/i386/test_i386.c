/**
 * @file test_i386.c
 * @brief The Linux layer as an i386 guest reaches it: `int 0x80` and
 * `sysenter` with i386 numbers and 32-bit layouts, the initial stack and
 * auxiliary vector, the vDSO page, memory below 4 GiB, set_thread_area,
 * 64-bit file offsets and the 32-bit signal frames, over the mock x86 CPU
 * (runtime/cpus/x86), with handlers and thunks standing in for lifted code.
 */
#include "abi_i386.h"
#include "alsa.h"
#include "arch.h"
#include "compat.h"
#include "hostio.h"
#include "linux_priv.h"
#include "x86.h"
#include "runner.h"
#include "thunks/tg.h"
#include "vdso_i386.h"

#include <stdlib.h>
#include <pthread.h>
#include <sys/mman.h>
#include <unistd.h>
#include <string.h>

enum { IMG = 0x08048000, VDSO = 0x0804c000, THUNKS = 0x0804d000 };

static const rl_linux_segment segments[] = {
    { IMG, L_PAGE, 0, L_PAGE, RL_LINUX_RX },
    { IMG + L_PAGE, 2 * L_PAGE, L_PAGE, L_PAGE, RL_LINUX_RW },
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
        .base = IMG,
        .span = 3 * L_PAGE,
        .entry = IMG + 0x100,
        .phdr = IMG + 0x34,
        .phent = 32,
        .phnum = 3,
    },
    { .name = "data", .role = RL_LINUX_DATA, .paths = conf_paths, .path_count = 1, .file = conf_bytes, .file_size = sizeof conf_bytes - 1 },
};
static rl_linux_program prog = {
    .name = "prog",
    .exec_path = "/bin/prog",
    .modules = modules,
    .module_count = 2,
    .code_lo = IMG,
    .code_hi = THUNKS + 2 * L_PAGE,
    .stack_size = 0x800000,
    .hwcap = 0x178bfbff,
    .image_id = image_id,
    .vdso_base = VDSO,
};

static uint64_t thunk_calls;

static uint64_t thunk_a(rl_ctx *c, uint8_t *mem) { (void)c; (void)mem; thunk_calls += 1; return 0; }
static uint64_t thunk_b(rl_ctx *c, uint8_t *mem) { (void)c; (void)mem; thunk_calls += 10; return 0; }
static uint64_t thunk_c(rl_ctx *c, uint8_t *mem) { (void)c; (void)mem; thunk_calls += 100; return 0; }

static const tg_fn z_fns[] = { { "adler32", thunk_a }, { "crc32", thunk_b } };
static const tg_fn gl_fns[] = { { "glBegin", thunk_c } };
static const tg_lib z_lib = { "libz.so.1", 2, z_fns, 0, NULL, 0, NULL, NULL };
static const tg_lib gl_lib = { "libGL.so.1", 1, gl_fns, 0, NULL, 0, NULL, NULL };
static const void *const thunk_tables[] = { &z_lib, &gl_lib };

static char *g_args[] = { "prog", "one", "two words" };

static rl_ctx *boot_with_thunks(const void *const *libs, uint32_t count, uint32_t slots)
{
    rl_x86_set_trampoline(1);
    memset(image, 0, sizeof image);
    prog.thunk_base = THUNKS;
    prog.thunk_slots = slots;
    prog.thunk_libs = libs;
    prog.thunk_lib_count = count;
    rl_ctx *c = NULL;
    if (lx_start(&prog, 3, g_args, &c) != 0)
        return NULL;
    return c;
}

static rl_ctx *boot(void) { return boot_with_thunks(thunk_tables, 2, 8); }

/** @brief The registers of the context the tests last looked at, copied out and in through the CPU layer. */
static rl_x86_regs shadow;

static rl_x86_regs *mock_regs(rl_ctx *c)
{
    rl_x86_regs_get(c, &shadow);
    return &shadow;
}

/** @brief Writes the shadow registers the test changed back to c. */
static void regs_put(rl_ctx *c) { rl_x86_regs_set(c, &shadow); }

static uint8_t *at(uint64_t a) { return rl_mem_base() + a; }

static uint32_t rd32(uint64_t a)
{
    uint32_t v;
    memcpy(&v, at(a), 4);
    return v;
}

static void wr32(uint64_t a, uint32_t v) { memcpy(at(a), &v, 4); }

static void put_str(uint64_t a, const char *s) { memcpy(at(a), s, strlen(s) + 1); }

static int64_t result(rl_ctx *c)
{
    uint32_t e = mock_regs(c)->eax;
    return e >= 0xfffff000u ? (int64_t)(int32_t)e : (int64_t)e;
}

static int64_t call(rl_ctx *c, bool sysenter, uint32_t nr, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3, uint32_t a4, uint32_t a5)
{
    rl_x86_regs *r = mock_regs(c);
    r->eax = nr;
    r->ebx = a0;
    r->ecx = a1;
    r->edx = a2;
    r->esi = a3;
    r->edi = a4;
    r->ebp = a5;
    regs_put(c);
    int rc = sysenter ? rl_sysenter(c, rl_mem_base()) : rl_int80(c, rl_mem_base());
    return rc == RL_PENDING ? INT64_MIN : result(c);
}

static int64_t sys(rl_ctx *c, uint32_t nr, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3, uint32_t a4, uint32_t a5)
{
    return call(c, false, nr, a0, a1, a2, a3, a4, a5);
}

TEST(i386_ldt_and_io_permissions_validate_arguments_first)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    CHECK_EQ(sys(c, 110, 4, 0, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, 110, 1, 0, 0, 0, 0, 0), -L_EPERM);
    CHECK_EQ(sys(c, 110, 0, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, 101, 65535, 2, 1, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, 101, 0, 0, 1, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, 101, 0, 1, 1, 0, 0, 0), -L_EPERM);
    CHECK_EQ(sys(c, 101, 0, 1, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, 123, 0, 0, 16, 0, 0, 0), 0);
    const uint32_t buf = IMG + L_PAGE;
    uint32_t d[4] = {7, 0x12345000, 0xfffff, 0x51};
    CHECK_EQ(sys(c, 123, 2, buf, 256, 0, 0, 0), 128);
    memcpy(at(buf), d, sizeof d);
    CHECK_EQ(sys(c, 123, 0x11, buf, 16, 0, 0, 0), 0);
    CHECK_EQ(sys(c, 123, 0, buf, 128, 0, 0, 0), 128);
    CHECK_EQ(rd32(buf + 56), 0x5000ffff);
    CHECK_EQ(rd32(buf + 60), 0x12dff334);
    d[1] = d[2] = 0;
    d[3] = 0x28;
    memcpy(at(buf), d, sizeof d);
    CHECK_EQ(sys(c, 123, 0x11, buf, 16, 0, 0, 0), 0);
    CHECK_EQ(sys(c, 123, 0, buf, 128, 0, 0, 0), 128);
    CHECK_EQ(rd32(buf + 56), 0);
    CHECK_EQ(rd32(buf + 60), 0);
    CHECK_EQ(sys(c, 113, 0, 0, 0, 0, 0, 0), -L_ENOSYS);
    CHECK_EQ(sys(c, 166, 0, 0, 0, 0, 0, 0), -L_ENOSYS);
    CHECK_EQ((int32_t)sys(c, 123, 1, 0, 15, 0, 0, 0), -L_EINVAL);
    CHECK_EQ((int32_t)sys(c, 123, 1, 0, 16, 0, 0, 0), -L_EFAULT);
}

TEST(the_initial_stack_has_32_bit_words_and_the_i386_auxiliary_vector)
{
    setenv("RELIFT_LX_TEST", "value", 1);
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint32_t sp = mock_regs(c)->esp;
    CHECK_EQ(sp % 16, 0);
    CHECK_EQ(rd32(sp), 3);
    CHECK(strcmp((char *)at(rd32(sp + 4)), "prog") == 0);
    CHECK(strcmp((char *)at(rd32(sp + 8)), "one") == 0);
    CHECK(strcmp((char *)at(rd32(sp + 12)), "two words") == 0);
    CHECK_EQ(rd32(sp + 16), 0);
    uint32_t env = sp + 20;
    bool found = false;
    while (rd32(env)) {
        if (strcmp((char *)at(rd32(env)), "RELIFT_LX_TEST=value") == 0)
            found = true;
        env += 4;
    }
    CHECK(found);
    uint32_t aux = env + 4;
    uint32_t pagesz = 0, entry = 0, phdr = 0, phent = 0, hwcap = 0, sysinfo = 0, platform = 0;
    for (; rd32(aux); aux += 8) {
        uint32_t v = rd32(aux + 4);
        switch (rd32(aux)) {
        case L_AT_PAGESZ: pagesz = v; break;
        case L_AT_ENTRY: entry = v; break;
        case L_AT_PHDR: phdr = v; break;
        case L_AT_PHENT: phent = v; break;
        case L_AT_HWCAP: hwcap = v; break;
        case 32: sysinfo = v; break;
        case L_AT_PLATFORM: platform = v; break;
        default: break;
        }
    }
    CHECK_EQ(rd32(aux + 4), 0);
    CHECK_EQ(pagesz, 4096);
    CHECK_EQ(entry, IMG + 0x100);
    CHECK_EQ(phdr, IMG + 0x34);
    CHECK_EQ(phent, 32);
    CHECK_EQ(hwcap, 0x178bfbff);
    CHECK_EQ(sysinfo, VDSO);
    CHECK(strcmp((char *)at(platform), "i686") == 0);
    CHECK_EQ(mock_regs(c)->eflags, 0x202);
}

TEST(the_guest_space_is_4_gib_and_the_vdso_page_holds_the_entry_code)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    CHECK_EQ(lx.vm.size, 1ull << 32);
    CHECK(lx.stack_hi <= (1ull << 32));
    CHECK(lx_ok(VDSO, L_PAGE, RL_VM_R | RL_VM_X));
    CHECK(!lx_ok(VDSO, 1, RL_VM_W));
    CHECK_EQ(at(VDSO)[LX_I386_VDSO_VSYSCALL], 0x51);
    CHECK_EQ(at(VDSO)[LX_I386_VDSO_SYSENTER_RETURN], 0x5d);
    CHECK_EQ(at(VDSO)[LX_I386_VDSO_SIGRETURN + 2], 119);
    CHECK_EQ(at(VDSO)[LX_I386_VDSO_RT_SIGRETURN + 1], 173);
}

TEST(int_0x80_and_sysenter_give_the_same_results)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    CHECK_EQ(sys(c, I386_getpid, 0, 0, 0, 0, 0, 0), lx.pid);
    CHECK_EQ(call(c, true, I386_getpid, 0, 0, 0, 0, 0, 0), lx.pid);
    CHECK_EQ(mock_regs(c)->eip, VDSO + LX_I386_VDSO_SYSENTER_RETURN);
    CHECK_EQ(sys(c, 9999, 0, 0, 0, 0, 0, 0), -L_ENOSYS);
    uint32_t sp = mock_regs(c)->esp;
    wr32(sp - 64, 0x1234);
    mock_regs(c)->ebp = (uint32_t)(sp - 64);
    regs_put(c);
    put_str(0x08049000, "x");
    int64_t r = call(c, true, I386_mmap2, 0, L_PAGE, L_PROT_READ | L_PROT_WRITE, L_MAP_PRIVATE | L_MAP_ANONYMOUS, 0xffffffffu, 0);
    CHECK(r > 0 && r < (int64_t)(1ull << 32));
    CHECK_EQ(sys(c, I386_munmap, (uint32_t)r, L_PAGE, 0, 0, 0, 0), 0);
}

TEST(mmap2_counts_the_offset_in_pages_and_maps_below_4_gib)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    put_str(0x08049000, "/lib/gconv/conf");
    int64_t fd = sys(c, I386_open, 0x08049000, I386_O_LARGEFILE, 0, 0, 0, 0);
    CHECK(fd >= 3);
    int64_t m = sys(c, I386_mmap2, 0, L_PAGE, L_PROT_READ, L_MAP_PRIVATE, (uint32_t)fd, 0);
    CHECK(m > 0 && m < (int64_t)(1ull << 32));
    CHECK(memcmp(at((uint64_t)m), "alias a b\n", 10) == 0);
    int64_t anon = sys(c, I386_mmap2, 0, 3 * L_PAGE, L_PROT_READ | L_PROT_WRITE, L_MAP_PRIVATE | L_MAP_ANONYMOUS, 0xffffffffu, 0);
    CHECK(anon > 0 && anon + 3 * (int64_t)L_PAGE <= (int64_t)lx.stack_lo);
    int64_t again = sys(c, I386_mmap2, 0, 3 * L_PAGE, L_PROT_READ | L_PROT_WRITE, L_MAP_PRIVATE | L_MAP_ANONYMOUS, 0xffffffffu, 0);
    CHECK(again > 0 && again != anon);
}

TEST(stat64_has_the_i386_layout_and_llseek_returns_a_64_bit_offset)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    put_str(0x08049000, "/lib/gconv/conf");
    int64_t fd = sys(c, I386_open, 0x08049000, 0, 0, 0, 0, 0);
    CHECK(fd >= 3);
    CHECK_EQ(sys(c, I386_fstat64, (uint32_t)fd, 0x08049100, 0, 0, 0, 0), 0);
    uint64_t size;
    memcpy(&size, at(0x08049100 + 44), 8);
    CHECK_EQ(size, 10);
    CHECK_EQ(rd32(0x08049100 + 16) & L_S_IFMT, L_S_IFREG);
    CHECK_EQ(sys(c, I386_stat64, 0x08049000, 0x08049200, 0, 0, 0, 0), 0);
    memcpy(&size, at(0x08049200 + 44), 8);
    CHECK_EQ(size, 10);
    CHECK_EQ(sys(c, I386_llseek, (uint32_t)fd, 0, 6, 0x08049300, L_SEEK_SET, 0), 0);
    uint64_t off;
    memcpy(&off, at(0x08049300), 8);
    CHECK_EQ(off, 6);
    CHECK_EQ(sys(c, I386_read, (uint32_t)fd, 0x08049400, 64, 0, 0, 0), 4);
    CHECK_EQ(sys(c, I386_pread64, (uint32_t)fd, 0x08049400, 64, 2, 0, 0), 8);
    CHECK(memcmp(at(0x08049400), "ias a b\n", 8) == 0);
    CHECK_EQ(sys(c, I386_pread64, (uint32_t)fd, 0x08049400, 64, 0, 1, 0), 0);
}

TEST(the_time_calls_take_the_32_bit_structure_unless_they_are_time64)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    memset(at(0x08049000), 0xee, 32);
    CHECK_EQ(sys(c, I386_clock_gettime, L_CLOCK_REALTIME, 0x08049000, 0, 0, 0, 0), 0);
    CHECK(rd32(0x08049000) > 1700000000u);
    CHECK_EQ(rd32(0x08049008), 0xeeeeeeeeu);
    CHECK_EQ(sys(c, I386_clock_gettime64, L_CLOCK_REALTIME, 0x08049100, 0, 0, 0, 0), 0);
    int64_t sec;
    memcpy(&sec, at(0x08049100), 8);
    CHECK(sec > 1700000000);
    wr32(0x08049200, 0);
    wr32(0x08049204, 1000000);
    CHECK_EQ(sys(c, I386_nanosleep, 0x08049200, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, I386_gettimeofday, 0x08049300, 0, 0, 0, 0, 0), 0);
    CHECK(rd32(0x08049300) > 1700000000u);
}

TEST(set_thread_area_picks_an_entry_and_the_selector_resolves_to_its_base)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint32_t desc[4] = { 0xffffffffu, 0x0804a123, 0xfffff, 0x51 };
    memcpy(at(0x08049000), desc, 16);
    CHECK_EQ(sys(c, I386_set_thread_area, 0x08049000, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(rd32(0x08049000), 12);
    CHECK_EQ(mock_regs(c)->tls_base[0], 0x0804a123);
    CHECK(mock_regs(c)->tls_used & 1);
    memcpy(at(0x08049100), desc, 16);
    CHECK_EQ(sys(c, I386_set_thread_area, 0x08049100, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(rd32(0x08049100), 13);
    wr32(0x08049200, 12);
    CHECK_EQ(sys(c, I386_get_thread_area, 0x08049200, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(rd32(0x08049204), 0x0804a123);
    wr32(0x08049300, 6);
    CHECK_EQ(sys(c, I386_set_thread_area, 0x08049300, 0, 0, 0, 0, 0), -L_EINVAL);
}

TEST(loading_a_segment_register_resolves_the_tls_descriptor_base)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint32_t desc[4] = { 0xffffffffu, 0x0804a123, 0xfffff, 0x51 };
    memcpy(at(0x08049000), desc, 16);
    CHECK_EQ(sys(c, I386_set_thread_area, 0x08049000, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(rl_x86_load_seg(c, 5, 0x63), 0x0804a123);
    CHECK_EQ(rl_x86_load_seg(c, 4, 0x63), 0x0804a123);
    CHECK_EQ(rl_x86_load_seg(c, 5, 0), 0);
    CHECK_EQ(rl_x86_load_seg(c, 3, 0x2b), 0);
}

TEST(clone_registers_give_the_child_zero_its_stack_and_its_own_tls_entry)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    rl_x86_regs *cur = mock_regs(c);
    cur->esp = 0xbfff0000u;
    cur->eip = IMG + 0x200;
    cur->eax = 77;
    regs_put(c);
    uint32_t desc[4] = { 0xffffffffu, 0x0805f000, 0xfffff, 0x51 };
    memcpy(at(0x08049000), desc, 16);
    struct rl_thread *rt = rl_thread_alloc();
    CHECK(rt != NULL);
    uint64_t a[6] = { L_CLONE_THREAD_SET | L_CLONE_SETTLS, 0xbfe00000u, 0, 0x08049000, 0, 0 };
    CHECK_EQ(lx_arch_clone_regs(rt->ctx, c, a[0], a), 0);
    rl_x86_regs *n = mock_regs(rt->ctx);
    CHECK_EQ(n->eax, 0);
    CHECK_EQ(n->esp, 0xbfe00000u);
    CHECK_EQ(n->eip, IMG + 0x200);
    CHECK_EQ(n->tls_base[0], 0x0805f000);
    CHECK_EQ(rd32(0x08049000), 12);
    rl_thread_free(rt);
}

TEST(open_flags_and_fcntl_use_the_x86_values)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    put_str(0x08049000, "/dev/null");
    int64_t fd = sys(c, I386_open, 0x08049000, I386_O_LARGEFILE | L_O_NONBLOCK | 1, 0, 0, 0, 0);
    CHECK(fd >= 3);
    int64_t fl = sys(c, I386_fcntl64, (uint32_t)fd, L_F_GETFL, 0, 0, 0, 0);
    CHECK(fl >= 0 && (fl & L_O_NONBLOCK) && (fl & 3) == 1);
    CHECK_EQ(sys(c, I386_fcntl64, (uint32_t)fd, L_F_SETFL, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, I386_fcntl64, (uint32_t)fd, L_F_GETFL, 0, 0, 0, 0) & L_O_NONBLOCK, 0);
    CHECK_EQ(sys(c, I386_close, (uint32_t)fd, 0, 0, 0, 0, 0), 0);
    put_str(0x08049000, "/lib/gconv/conf");
    CHECK(sys(c, I386_open, 0x08049000, I386_O_LARGEFILE | I386_O_NOFOLLOW, 0, 0, 0, 0) >= 3);
}

TEST(getrlimit_has_32_bit_words_and_prlimit64_has_64_bit_words)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    memset(at(0x08049000), 0, 32);
    CHECK_EQ(sys(c, I386_ugetrlimit, L_RLIMIT_CPU, 0x08049000, 0, 0, 0, 0), 0);
    CHECK_EQ(rd32(0x08049000), 0xffffffffu);
    CHECK_EQ(rd32(0x08049004), 0xffffffffu);
    CHECK_EQ(rd32(0x08049008), 0);
    CHECK_EQ(sys(c, I386_prlimit64, 0, L_RLIMIT_CPU, 0, 0x08049100, 0, 0), 0);
    uint64_t v;
    memcpy(&v, at(0x08049100), 8);
    CHECK_EQ(v, ~0ull);
}

TEST(sigaction_and_sigaltstack_use_the_32_bit_structures)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint32_t act[5] = { 0x08048200, L_SA_SIGINFO | L_SA_RESTORER, 0x08048300, 0x2, 0 };
    memcpy(at(0x08049000), act, 20);
    CHECK_EQ(sys(c, I386_rt_sigaction, L_SIGUSR1, 0x08049000, 0x08049100, 8, 0, 0), 0);
    CHECK_EQ(sys(c, I386_rt_sigaction, L_SIGUSR1, 0, 0x08049200, 8, 0, 0), 0);
    CHECK(memcmp(at(0x08049200), act, 12) == 0);
    CHECK_EQ(rd32(0x08049200 + 12), 2);
    CHECK_EQ(sys(c, I386_rt_sigaction, L_SIGUSR1, 0, 0x08049200, 4, 0, 0), -L_EINVAL);
    wr32(0x08049300, 0x08050000);
    wr32(0x08049304, 0);
    wr32(0x08049308, 0x4000);
    CHECK_EQ(sys(c, I386_sigaltstack, 0x08049300, 0x08049400, 0, 0, 0, 0), 0);
    CHECK_EQ(rd32(0x08049404), L_SS_DISABLE);
    CHECK_EQ(sys(c, I386_sigaltstack, 0, 0x08049400, 0, 0, 0, 0), 0);
    CHECK_EQ(rd32(0x08049400), 0x08050000);
    CHECK_EQ(rd32(0x08049408), 0x4000);
}

static uint32_t seen_sig, seen_info, seen_uc, seen_ret, seen_eip, seen_eax, seen_esp, seen_gs, seen_fpstate;

static uint64_t rt_handler(rl_ctx *c, uint8_t *mem)
{
    rl_x86_regs *r = mock_regs(c);
    seen_ret = rd32(r->esp);
    seen_sig = rd32(r->esp + 4);
    seen_info = rd32(r->esp + 8);
    seen_uc = rd32(r->esp + 12);
    seen_eip = rd32(seen_uc + I386_UC_MCONTEXT + I386_SC_EIP);
    seen_eax = rd32(seen_uc + I386_UC_MCONTEXT + I386_SC_EAX);
    seen_esp = rd32(seen_uc + I386_UC_MCONTEXT + I386_SC_ESP);
    seen_gs = rd32(seen_uc + I386_UC_MCONTEXT + I386_SC_GS);
    seen_fpstate = rd32(seen_uc + I386_UC_MCONTEXT + I386_SC_FPSTATE);
    wr32(seen_uc + I386_UC_MCONTEXT + I386_SC_EAX, 0x4242);
    wr32(seen_uc + I386_UC_MCONTEXT + I386_SC_EIP, rd32(seen_uc + I386_UC_MCONTEXT + I386_SC_EIP));
    r->eax = I386_rt_sigreturn;
    regs_put(c);
    rl_int80(c, mem);
    return RL_PENDING;
}

TEST(an_rt_signal_frame_has_the_kernel_layout_and_sigreturn_restores_the_registers)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint32_t act[5] = { 0x08048200, L_SA_SIGINFO | L_SA_RESTORER, 0x08048300, 0, 0 };
    memcpy(at(0x08049000), act, 20);
    CHECK_EQ(sys(c, I386_rt_sigaction, L_SIGUSR1, 0x08049000, 0, 8, 0, 0), 0);
    CHECK_EQ(rl_dispatch_set(IMG + 0x200, rt_handler), 0);
    rl_x86_regs *r = mock_regs(c);
    r->gs = 0x63;
    r->eip = IMG + 0x150;
    regs_put(c);
    uint32_t sp0 = r->esp;
    sys(c, I386_tgkill, (uint32_t)lx.pid, (uint32_t)lx_cur()->tid, L_SIGUSR1, 0, 0, 0);
    CHECK_EQ(seen_sig, L_SIGUSR1);
    CHECK_EQ(seen_ret, 0x08048300);
    CHECK_EQ(seen_info, seen_uc - L_SIGINFO_BYTES);
    CHECK_EQ(seen_eax, 0);
    CHECK_EQ(seen_eip, IMG + 0x150);
    CHECK_EQ(seen_esp, sp0);
    CHECK_EQ(seen_gs, 0x63);
    CHECK(seen_fpstate > seen_uc);
    CHECK_EQ((seen_info - 16 + 4) % 16, 0);
    CHECK_EQ(r->eax, 0x4242);
    CHECK_EQ(r->esp, sp0);
    CHECK_EQ(r->eip, IMG + 0x150);
    CHECK_EQ(r->ebx, (uint32_t)lx.pid);
}

static uint64_t old_handler(rl_ctx *c, uint8_t *mem)
{
    rl_x86_regs *r = mock_regs(c);
    seen_ret = rd32(r->esp);
    seen_sig = rd32(r->esp + 4);
    r->eax = I386_sigreturn;
    regs_put(c);
    rl_int80(c, mem);
    return RL_PENDING;
}

TEST(a_plain_handler_gets_the_old_frame_and_the_vdso_sigreturn)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint32_t act[5] = { 0x08048200, 0, 0, 0, 0 };
    memcpy(at(0x08049000), act, 20);
    CHECK_EQ(sys(c, I386_rt_sigaction, L_SIGUSR2, 0x08049000, 0, 8, 0, 0), 0);
    CHECK_EQ(rl_dispatch_set(IMG + 0x200, old_handler), 0);
    mock_regs(c)->eax = 99;
    regs_put(c);
    seen_sig = 0;
    CHECK_EQ(sys(c, I386_tgkill, (uint32_t)lx.pid, (uint32_t)lx_cur()->tid, L_SIGUSR2, 0, 0, 0), 0);
    CHECK_EQ(seen_sig, L_SIGUSR2);
    CHECK_EQ(seen_ret, VDSO + LX_I386_VDSO_SIGRETURN);
}

TEST(uname_reports_i686_and_sysinfo_fits_32_bits)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    CHECK_EQ(sys(c, I386_uname, 0x08049000, 0, 0, 0, 0, 0), 0);
    CHECK(strcmp((char *)at(0x08049000 + 65 * 4), "i686") == 0);
    memset(at(0x08049100), 0xaa, 80);
    CHECK_EQ(sys(c, I386_sysinfo, 0x08049100, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(rd32(0x08049100 + 52), 1);
    CHECK_EQ(at(0x08049100)[64], 0xaa);
}

TEST(readv_reads_8_byte_iovecs_and_epoll_events_are_packed)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    CHECK_EQ(sys(c, I386_pipe, 0x08049000, 0, 0, 0, 0, 0), 0);
    int64_t fd = rd32(0x08049000);
    int64_t wfd = rd32(0x08049004);
    put_str(0x08049050, "alias a b\n");
    CHECK_EQ(sys(c, I386_write, (uint32_t)wfd, 0x08049050, 10, 0, 0, 0), 10);
    wr32(0x08049100, 0x08049200);
    wr32(0x08049104, 5);
    wr32(0x08049108, 0x08049300);
    wr32(0x0804910c, 5);
    CHECK_EQ(sys(c, I386_readv, (uint32_t)fd, 0x08049100, 2, 0, 0, 0), 10);
    CHECK(memcmp(at(0x08049200), "alias", 5) == 0);
    CHECK(memcmp(at(0x08049300), " a b\n", 5) == 0);
    int64_t ev = sys(c, I386_eventfd2, 0, 0, 0, 0, 0, 0);
    int64_t ep = sys(c, I386_epoll_create1, 0, 0, 0, 0, 0, 0);
    CHECK(ev >= 3 && ep >= 3);
    uint8_t e[12] = { 0 };
    uint32_t in = 1;
    uint64_t data = 0x1122334455667788ull;
    memcpy(e, &in, 4);
    memcpy(e + 4, &data, 8);
    memcpy(at(0x08049400), e, 12);
    CHECK_EQ(sys(c, I386_epoll_ctl, (uint32_t)ep, 1, (uint32_t)ev, 0x08049400, 0, 0), 0);
    uint64_t one = 1;
    memcpy(at(0x08049500), &one, 8);
    CHECK_EQ(sys(c, I386_write, (uint32_t)ev, 0x08049500, 8, 0, 0, 0), 8);
    memset(at(0x08049600), 0, 32);
    CHECK_EQ(sys(c, I386_epoll_wait, (uint32_t)ep, 0x08049600, 4, 100, 0, 0), 1);
    CHECK_EQ(rd32(0x08049600), 1);
    CHECK(memcmp(at(0x08049604), &data, 8) == 0);
    CHECK_EQ(rd32(0x0804960c), 0);
}

/** @brief socketcall(2): the call number in ebx and the guest block of 32-bit words in ecx. */
static int64_t sockcall(rl_ctx *c, uint32_t call, uint32_t at, const uint32_t w[], unsigned n)
{
    memcpy(rl_mem_base() + at, w, 4ull * n);
    return sys(c, I386_socketcall, call, at, 0, 0, 0, 0);
}

static int64_t wait_status32(rl_ctx *c, int64_t pid, uint32_t call)
{
    const uint32_t buf = 0x08049f00;
    wr32(buf, 0xdeadbeef);
    int64_t r = call == I386_waitpid ? sys(c, I386_waitpid, (uint32_t)pid, buf, 0, 0, 0, 0)
                                     : sys(c, I386_wait4, (uint32_t)pid, buf, 0, 0, 0, 0);
    return r == pid ? (int64_t)rd32(buf) : -1;
}

TEST(fork_and_vfork_give_the_child_zero_and_waitpid_and_wait4_report_its_status)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    int64_t pid = sys(c, I386_fork, 0, 0, 0, 0, 0, 0);
    if (pid == 0)
        _exit(5);
    CHECK(pid > 0);
    CHECK_EQ(wait_status32(c, pid, I386_waitpid), 5 << 8);
    pid = sys(c, I386_vfork, 0, 0, 0, 0, 0, 0);
    if (pid == 0)
        _exit(6);
    CHECK(pid > 0);
    for (unsigned i = 0; i < 19; i++)
        wr32(0x08049f40 + 4 * i, 0x11111111u);
    CHECK_EQ(sys(c, I386_wait4, (uint32_t)pid, 0x08049f00, 0, 0x08049f40, 0, 0), pid);
    CHECK_EQ(rd32(0x08049f00), 6u << 8);
    CHECK(rd32(0x08049f40 + 4 * 17) != 0x11111111u);
    CHECK_EQ(rd32(0x08049f40 + 4 * 18), 0x11111111u);
    CHECK_EQ(sys(c, I386_wait4, 0xffffffffu, 0, 1, 0, 0, 0), -L_ECHILD);
}

TEST(socketcall_runs_tcp_over_loopback_with_32_bit_arguments_and_timeouts)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    const uint32_t m = 0x08049000;
    int64_t ls = sockcall(c, I386_SYS_SOCKET, m, (uint32_t[]){ 2, 1, 0 }, 3);
    CHECK(ls >= 3);
    wr32(m + 0x20, 1);
    CHECK_EQ(sockcall(c, I386_SYS_SETSOCKOPT, m, (uint32_t[]){ (uint32_t)ls, 1, 2, m + 0x20, 4 }, 5), 0);
    uint8_t sin[16] = { 2, 0, 0, 0, 127, 0, 0, 1 };
    memcpy(at(m + 0x40), sin, 16);
    CHECK_EQ(sockcall(c, I386_SYS_BIND, m, (uint32_t[]){ (uint32_t)ls, m + 0x40, 16 }, 3), 0);
    CHECK_EQ(sockcall(c, I386_SYS_LISTEN, m, (uint32_t[]){ (uint32_t)ls, 4 }, 2), 0);
    wr32(m + 0x60, 16);
    CHECK_EQ(sockcall(c, I386_SYS_GETSOCKNAME, m, (uint32_t[]){ (uint32_t)ls, m + 0x40, m + 0x60 }, 3), 0);
    CHECK_EQ(rd32(m + 0x60), 16);
    memcpy(sin, at(m + 0x40), 16);
    CHECK(sin[0] == 2 && (sin[2] || sin[3]) && sin[4] == 127);
    int64_t cs = sockcall(c, I386_SYS_SOCKET, m, (uint32_t[]){ 2, 1, 0 }, 3);
    CHECK_EQ(sockcall(c, I386_SYS_CONNECT, m, (uint32_t[]){ (uint32_t)cs, m + 0x40, 16 }, 3), 0);
    wr32(m + 0x60, 16);
    int64_t as = sockcall(c, I386_SYS_ACCEPT4, m, (uint32_t[]){ (uint32_t)ls, m + 0x80, m + 0x60, 02000000 }, 4);
    CHECK(as >= 3);
    CHECK(lx.fds[as].cloexec);
    put_str(m + 0x100, "ping");
    CHECK_EQ(sockcall(c, I386_SYS_SEND, m, (uint32_t[]){ (uint32_t)cs, m + 0x100, 4, 0 }, 4), 4);
    CHECK_EQ(sockcall(c, I386_SYS_RECV, m, (uint32_t[]){ (uint32_t)as, m + 0x200, 64, 0 }, 4), 4);
    CHECK(memcmp(at(m + 0x200), "ping", 4) == 0);
    wr32(m + 0x300, 50000);
    wr32(m + 0x2fc, 0);
    CHECK_EQ(sockcall(c, I386_SYS_SETSOCKOPT, m, (uint32_t[]){ (uint32_t)as, 1, 20, m + 0x2fc, 8 }, 5), 0);
    uint64_t t0 = rl_clock_ns();
    CHECK_EQ(sockcall(c, I386_SYS_RECV, m, (uint32_t[]){ (uint32_t)as, m + 0x200, 64, 0 }, 4), -L_EAGAIN);
    CHECK(rl_clock_ns() - t0 >= 40000000ull);
    wr32(m + 0x310, 4);
    CHECK_EQ(sockcall(c, I386_SYS_GETSOCKOPT, m, (uint32_t[]){ (uint32_t)as, 1, 20, m + 0x320, m + 0x310 }, 5), 0);
    CHECK_EQ(rd32(m + 0x310), 4);
    wr32(m + 0x310, 8);
    CHECK_EQ(sockcall(c, I386_SYS_GETSOCKOPT, m, (uint32_t[]){ (uint32_t)as, 1, 20, m + 0x320, m + 0x310 }, 5), 0);
    CHECK_EQ(rd32(m + 0x310), 8);
    CHECK_EQ(rd32(m + 0x320), 0);
    CHECK_EQ(rd32(m + 0x324), 50000);
    int64_t tv[2] = { 0, 20000 };
    memcpy(at(m + 0x330), tv, 16);
    CHECK_EQ(sys(c, I386_setsockopt, (uint32_t)as, 1, 66, m + 0x330, 16, 0), 0);
    t0 = rl_clock_ns();
    CHECK_EQ(sockcall(c, I386_SYS_RECV, m, (uint32_t[]){ (uint32_t)as, m + 0x200, 64, 0 }, 4), -L_EAGAIN);
    CHECK(rl_clock_ns() - t0 >= 15000000ull);
    CHECK_EQ(sockcall(c, 99, m, (uint32_t[]){ 0 }, 1), -L_EINVAL);
}

TEST(socketcall_passes_a_descriptor_in_a_12_byte_control_message)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    const uint32_t m = 0x08049000;
    CHECK_EQ(sockcall(c, I386_SYS_SOCKETPAIR, m, (uint32_t[]){ 1, 1 | 02000000, 0, m + 0x10 }, 4), 0);
    int32_t sv[2];
    memcpy(sv, at(m + 0x10), 8);
    CHECK_EQ(sys(c, I386_pipe, m + 0x20, 0, 0, 0, 0, 0), 0);
    int32_t pp[2];
    memcpy(pp, at(m + 0x20), 8);
    put_str(m + 0x40, "pipe");
    CHECK_EQ(sys(c, I386_write, (uint32_t)pp[1], m + 0x40, 4, 0, 0, 0), 4);
    put_str(m + 0x100, "hello");
    uint32_t iov[2] = { m + 0x100, 5 };
    memcpy(at(m + 0x180), iov, 8);
    uint32_t ctl[4] = { 16, 1, 1, (uint32_t)pp[0] };
    memcpy(at(m + 0x200), ctl, 16);
    uint32_t hdr[7] = { 0, 0, m + 0x180, 1, m + 0x200, 16, 0 };
    memcpy(at(m + 0x280), hdr, 28);
    CHECK_EQ(sockcall(c, I386_SYS_SENDMSG, m, (uint32_t[]){ (uint32_t)sv[0], m + 0x280, 0 }, 3), 5);
    uint32_t riov[2] = { m + 0x300, 64 };
    memcpy(at(m + 0x180), riov, 8);
    memset(at(m + 0x200), 0, 16);
    uint32_t rhdr[7] = { 0, 0, m + 0x180, 1, m + 0x200, 16, 0xffffffffu };
    memcpy(at(m + 0x280), rhdr, 28);
    CHECK_EQ(sockcall(c, I386_SYS_RECVMSG, m, (uint32_t[]){ (uint32_t)sv[1], m + 0x280, 0x40000000 }, 3), 5);
    CHECK(memcmp(at(m + 0x300), "hello", 5) == 0);
    memcpy(rhdr, at(m + 0x280), 28);
    CHECK_EQ(rhdr[5], 16u);
    CHECK_EQ(rhdr[6], 0x40000000u);
    memcpy(ctl, at(m + 0x200), 16);
    CHECK(ctl[0] == 16 && ctl[1] == 1 && ctl[2] == 1 && ctl[3] > 2 && ctl[3] != (uint32_t)pp[0]);
    CHECK(lx.fds[ctl[3]].cloexec);
    CHECK_EQ(sys(c, I386_read, ctl[3], m + 0x400, 16, 0, 0, 0), 4);
    CHECK(memcmp(at(m + 0x400), "pipe", 4) == 0);
}

TEST(read_implies_exec_adds_prot_exec_for_a_program_that_asks_for_it)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    CHECK_EQ(lx_prot_implied(L_PROT_READ), L_PROT_READ);
    prog.read_implies_exec = true;
    CHECK_EQ(lx_prot_implied(L_PROT_READ), L_PROT_READ | L_PROT_EXEC);
    CHECK_EQ(lx_prot_implied(L_PROT_NONE), L_PROT_NONE);
    int64_t m = sys(c, I386_mmap2, 0, L_PAGE, L_PROT_READ, L_MAP_PRIVATE | L_MAP_ANONYMOUS, 0xffffffffu, 0);
    prog.read_implies_exec = false;
    CHECK(m > 0);
    CHECK(lx_ok((uint64_t)m, L_PAGE, RL_VM_X));
}

TEST(wrapped_library_functions_get_16_byte_dispatch_slots_in_library_order)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    CHECK(lx_thunk_lib_wrapped("libz.so.1"));
    CHECK(!lx_thunk_lib_wrapped("libc.so.6"));
    CHECK_EQ(lx_thunk_lookup("libz.so.1", "adler32"), THUNKS);
    CHECK_EQ(lx_thunk_lookup("libz.so.1", "crc32"), THUNKS + 16);
    CHECK_EQ(lx_thunk_lookup("libGL.so.1", "glBegin"), THUNKS + 32);
    CHECK_EQ(lx_thunk_lookup("libz.so.1", "inflate"), 0);
    CHECK_EQ(lx_thunk_lookup("libm.so.6", "sin"), 0);
    CHECK(rl_dispatch_find(THUNKS) == thunk_a);
    CHECK(rl_dispatch_find(THUNKS + 16) == thunk_b);
    CHECK(rl_dispatch_find(THUNKS + 32) == thunk_c);
    CHECK(rl_dispatch_find(THUNKS + 48) == NULL);
    thunk_calls = 0;
    rl_dispatch_find(THUNKS)(c, rl_mem_base());
    rl_dispatch_find(THUNKS + 32)(c, rl_mem_base());
    CHECK_EQ(thunk_calls, 101);
}

TEST(a_wrapped_library_set_that_overflows_the_window_stops_the_start)
{
    memset(image, 0, sizeof image);
    prog.thunk_base = THUNKS;
    prog.thunk_slots = 2;
    prog.thunk_libs = thunk_tables;
    prog.thunk_lib_count = 2;
    rl_ctx *c = NULL;
    CHECK(lx_start(&prog, 3, g_args, &c) != 0);
}

TEST(the_thunk_heap_hands_out_zeroed_aligned_blocks_and_reuses_freed_ones)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint32_t a = tg_guest_alloc(24), b = tg_guest_alloc(24);
    CHECK(a && b && a != b);
    CHECK_EQ(a % 16, 0);
    CHECK_EQ(b % 16, 0);
    CHECK(lx_ok(a, 24, RL_VM_W));
    memset(at(a), 0x77, 32);
    tg_guest_free(a, 24);
    uint32_t again = tg_guest_alloc(30);
    CHECK_EQ(again, a);
    for (int i = 0; i < 32; i++)
        CHECK_EQ(at(again)[i], 0);
    uint32_t big = tg_guest_alloc(3 * L_PAGE + 1);
    CHECK(big && big % L_PAGE == 0);
    CHECK(lx_ok(big, 3 * L_PAGE, RL_VM_W));
    tg_guest_free(big, 3 * L_PAGE + 1);
    CHECK(!lx_ok(big, 1, RL_VM_R));
    CHECK(tg_mem_base() == rl_mem_base());
}

extern const tg_lib tg_lib_z;

TEST(a_call_to_a_wrapped_zlib_slot_runs_the_host_library_on_guest_memory)
{
    rl_ctx *c = boot_with_thunks((const void *const[]){ &tg_lib_z }, 1, 64);
    CHECK(c != NULL);
    uint64_t crc = lx_thunk_lookup("libz.so.1", "crc32");
    CHECK(crc != 0);
    rl_fn fn = rl_dispatch_find(crc);
    CHECK(fn != NULL);
    memcpy(at(0x08049000), "hello zlib", 10);
    uint32_t sp = mock_regs(c)->esp - 64;
    wr32(sp, 0x0badc0de);
    wr32(sp + 4, 0);
    wr32(sp + 8, 0x08049000);
    wr32(sp + 12, 10);
    mock_regs(c)->esp = sp;
    regs_put(c);
    uint64_t back = fn(c, rl_mem_base());
    CHECK_EQ(back, 0x0badc0de);
    CHECK_EQ(mock_regs(c)->esp, sp + 4);
    CHECK_EQ(mock_regs(c)->eax, 0x96b34bd1u);
}

static uint32_t data_seen_at;
static int bind_calls;

static void split_bind(void) { bind_calls++; }

static uint64_t wrapped_one(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    thunk_calls += 1000;
    return tg_i386_return(c, mem, 0);
}

static const tg_fn split_fns[] = { { "wrapped_one", wrapped_one } };
static const char *const split_lifted[] = { "lifted_one" };
static tg_data split_data[] = { { "shared_var", 4, 0 } };
static const tg_lib split_lib = { "libsplit.so.1", 1, split_fns, 1, split_lifted, 1, split_data, split_bind };
static const rl_linux_sym split_syms[] = {
    { "libsplit.so.1", "lifted_one", 0x08050400 },
    { "libsplit.so.1", "shared_var", 0x08051000 },
};

TEST(a_split_library_binds_wrapped_names_to_slots_and_lifted_names_to_the_guests_copy)
{
    prog.syms = split_syms;
    prog.sym_count = 2;
    bind_calls = 0;
    rl_ctx *c = boot_with_thunks((const void *const[]){ &split_lib }, 1, 8);
    CHECK(c != NULL);
    CHECK_EQ(bind_calls, 1);
    data_seen_at = split_data[0].at;
    CHECK_EQ(data_seen_at, 0x08051000);
    uint32_t wrapped = tg_guest_symbol("libsplit.so.1", "wrapped_one");
    CHECK_EQ(wrapped, THUNKS);
    CHECK_EQ(tg_guest_symbol("libsplit.so.1", "lifted_one"), 0x08050400);
    CHECK_EQ(tg_guest_symbol("libsplit.so.1", "missing"), 0);
    CHECK_EQ(tg_guest_symbol("libother.so", "wrapped_one"), 0);
    thunk_calls = 0;
    uint32_t sp = mock_regs(c)->esp - 32;
    wr32(sp, 0x0badc0de);
    mock_regs(c)->esp = sp;
    regs_put(c);
    CHECK(rl_dispatch_find(wrapped) != NULL);
    CHECK_EQ(rl_dispatch_find(wrapped)(c, rl_mem_base()), 0x0badc0de);
    CHECK_EQ(thunk_calls, 1000);
    CHECK(rl_dispatch_find(0x08050400) == NULL);
    uint32_t a = tg_guest_slot(thunk_a), b = tg_guest_slot(thunk_b);
    CHECK_EQ(a, THUNKS + 16);
    CHECK_EQ(b, THUNKS + 32);
    CHECK_EQ(tg_guest_slot(thunk_a), a);
    CHECK(rl_dispatch_find(a) == thunk_a);
    CHECK(rl_dispatch_find(b) == thunk_b);
}

TEST(a_library_data_symbol_the_guest_lacks_stops_the_start)
{
    memset(image, 0, sizeof image);
    prog.thunk_libs = (const void *const[]){ &split_lib };
    prog.thunk_lib_count = 1;
    prog.syms = split_syms;
    prog.sym_count = 1;
    prog.thunk_slots = 8;
    rl_ctx *c = NULL;
    CHECK(lx_start(&prog, 3, g_args, &c) != 0);
}

TEST(a_program_with_a_preload_gets_ld_preload_in_its_environment)
{
    prog.preload = "/lib/relift-thunks-d.so";
    rl_ctx *c = boot();
    prog.preload = NULL;
    CHECK(c != NULL);
    uint32_t sp = mock_regs(c)->esp;
    uint32_t env = sp + 4 * (1 + 3 + 1);
    bool found = false;
    for (; rd32(env); env += 4)
        if (strcmp((char *)at(rd32(env)), "LD_PRELOAD=/lib/relift-thunks-d.so") == 0)
            found = true;
    CHECK(found);
}

TEST(a_guest_range_takes_a_host_mapping_placed_into_it_and_returns_to_zeroed_guest_memory)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint32_t g = tg_guest_range(3 * L_PAGE + 1);
    CHECK(g != 0);
    CHECK_EQ(g % L_PAGE, 0);
    CHECK(lx_ok(g, 4 * L_PAGE, RL_VM_W));
    CHECK(g + 4ull * L_PAGE <= lx.stack_lo);
    int64_t other = sys(c, I386_mmap2, 0, L_PAGE, L_PROT_READ | L_PROT_WRITE, L_MAP_PRIVATE | L_MAP_ANONYMOUS, 0xffffffffu, 0);
    CHECK(other > 0 && ((uint64_t)other + L_PAGE <= g || (uint64_t)other >= g + 4ull * L_PAGE));
    int fd = memfd_create("placed", 0);
    CHECK(fd >= 0);
    CHECK_EQ(ftruncate(fd, 4 * L_PAGE), 0);
    uint8_t *shared = mmap(NULL, 4 * L_PAGE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    CHECK(shared != MAP_FAILED);
    memcpy(shared, "from the driver", 16);
    void *placed = mmap(at(g), 4 * L_PAGE, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd, 0);
    CHECK(placed == (void *)at(g));
    CHECK(memcmp(at(g), "from the driver", 16) == 0);
    memcpy(at(g) + L_PAGE, "guest wrote", 12);
    CHECK(memcmp(shared + L_PAGE, "guest wrote", 12) == 0);
    tg_guest_range_free(g, 3 * L_PAGE + 1);
    CHECK(!lx_ok(g, 1, RL_VM_R));
    uint32_t again = tg_guest_range(L_PAGE);
    CHECK(again != 0);
    for (int i = 0; i < 16; i++)
        CHECK_EQ(at(again)[i], 0);
    tg_guest_range_free(again, L_PAGE);
    munmap(shared, 4 * L_PAGE);
    close(fd);
}

static int64_t requeued, woke_first;

static void *futex_mover(void *arg)
{
    (void)arg;
    requeued = 0;
    for (int i = 0; i < 4000 && requeued == 0; i++) {
        requeued = lx_futex_requeue(0x08049000, 0, 0x08049100, 1);
        if (!requeued)
            usleep(1000);
    }
    woke_first = lx_futex_wake(0x08049000, 10, ~0u);
    usleep(20000);
    lx_futex_wake(0x08049100, 1, ~0u);
    return NULL;
}

TEST(futex_requeue_moves_a_waiter_to_the_second_futex_where_a_wake_finds_it)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    wr32(0x08049000, 7);
    pthread_t th;
    CHECK_EQ(pthread_create(&th, NULL, futex_mover, NULL), 0);
    uint64_t t0 = rl_clock_ns();
    CHECK_EQ(lx_futex_wait(0x08049000, 7, 5000000000ll, ~0u), 0);
    CHECK(rl_clock_ns() - t0 >= 15000000ull);
    pthread_join(th, NULL);
    CHECK_EQ(requeued, 1);
    CHECK_EQ(woke_first, 0);
}

/** @brief What the fake host kernel saw and what it answers with. */
static struct {
    unsigned long req;
    uint8_t in[2048];
    uint8_t out[2048];
    size_t out_n;
    int64_t rc;
} host;

static int64_t fake_host(void *ctx, unsigned long req, void *buf)
{
    (void)ctx;
    host.req = req;
    if (buf)
        memcpy(host.in, buf, 1300);
    if (buf && host.out_n)
        memcpy(buf, host.out, host.out_n);
    return host.rc;
}

static uint32_t ioc(unsigned dir, unsigned type, unsigned nr, unsigned size) { return dir << 30 | size << 16 | type << 8 | nr; }

static uint64_t h64(const uint8_t *b, unsigned at)
{
    uint64_t v;
    memcpy(&v, b + at, 8);
    return v;
}

TEST(alsa_sw_params_widen_the_longs_and_the_request_number_takes_the_host_size)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    memset(&host, 0, sizeof host);
    uint8_t g[104] = { 0 };
    uint32_t v[] = { 1, 2, 3, 0x1000, 0, 0x2000, 0xfffffff0u, 0, 0, 0xfffffffeu };
    memcpy(g, &v[0], 4);
    memcpy(g + 4, &v[1], 4);
    memcpy(g + 8, &v[2], 4);
    for (int i = 3; i < 10; i++)
        memcpy(g + 12 + 4 * (i - 3), &v[i], 4);
    uint32_t proto = 0x20010, ts = 1;
    memcpy(g + 40, &proto, 4);
    memcpy(g + 44, &ts, 4);
    memcpy(at(0x08049000), g, 104);
    CHECK_EQ(lx_alsa_ioctl_with(fake_host, NULL, rl_mem_base(), ioc(3, 'A', 0x13, 104), 0x08049000), 0);
    CHECK_EQ(host.req, ioc(3, 'A', 0x13, 136));
    CHECK_EQ(h64(host.in, 16), 0x1000);
    CHECK_EQ(h64(host.in, 32), 0x2000);
    CHECK_EQ(h64(host.in, 40), 0xfffffff0u);
    CHECK_EQ(h64(host.in, 64), 0xfffffffeu);
    uint32_t hp;
    memcpy(&hp, host.in + 72, 4);
    CHECK_EQ(hp, 0x20010);
    memcpy(&hp, host.in + 76, 4);
    CHECK_EQ(hp, 1);
    uint8_t answer[136] = { 0 };
    uint64_t boundary = 0x7fffffffffffffffull;
    memcpy(answer + 64, &boundary, 8);
    uint64_t avail_min = 480;
    memcpy(answer + 16, &avail_min, 8);
    memcpy(host.out, answer, sizeof answer);
    host.out_n = sizeof answer;
    CHECK_EQ(lx_alsa_ioctl_with(fake_host, NULL, rl_mem_base(), ioc(3, 'A', 0x13, 104), 0x08049000), 0);
    CHECK_EQ(rd32(0x08049000 + 12), 480);
    CHECK_EQ(rd32(0x08049000 + 36), 0xffffffffu);
}

TEST(alsa_status_and_delay_narrow_the_hosts_longs_into_the_guests_layout)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    memset(&host, 0, sizeof host);
    uint8_t st[152] = { 0 };
    uint32_t state = 3;
    memcpy(st, &state, 4);
    uint64_t trig[2] = { 5, 6 };
    memcpy(st + 8, trig, 16);
    uint64_t appl = 100, hw = 200, avail = 300;
    int64_t delay = -7;
    memcpy(st + 40, &appl, 8);
    memcpy(st + 48, &hw, 8);
    memcpy(st + 56, &delay, 8);
    memcpy(st + 64, &avail, 8);
    uint64_t audio[2] = { 9, 10 };
    memcpy(st + 96, audio, 16);
    memcpy(host.out, st, sizeof st);
    host.out_n = sizeof st;
    CHECK_EQ(lx_alsa_ioctl_with(fake_host, NULL, rl_mem_base(), ioc(2, 'A', 0x20, 128), 0x08049000), 0);
    CHECK_EQ(host.req, ioc(2, 'A', 0x20, 152));
    CHECK_EQ(rd32(0x08049000), 3);
    CHECK_EQ(rd32(0x08049000 + 8), 5);
    CHECK_EQ(rd32(0x08049000 + 40), 100);
    CHECK_EQ(rd32(0x08049000 + 44), 200);
    CHECK_EQ(rd32(0x08049000 + 48), (uint32_t)-7);
    CHECK_EQ(rd32(0x08049000 + 52), 300);
    CHECK_EQ(rd32(0x08049000 + 72), 9);
    memset(host.out, 0, 16);
    int64_t d = -3;
    memcpy(host.out, &d, 8);
    host.out_n = 8;
    CHECK_EQ(lx_alsa_ioctl_with(fake_host, NULL, rl_mem_base(), ioc(2, 'A', 0x21, 4), 0x08049100), 0);
    CHECK_EQ(host.req, ioc(2, 'A', 0x21, 8));
    CHECK_EQ(rd32(0x08049100), (uint32_t)-3);
}

TEST(alsa_writei_turns_the_guest_buffer_pointer_into_a_host_pointer_and_returns_frames)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    memset(&host, 0, sizeof host);
    wr32(0x08049200, 0);
    wr32(0x08049204, 0x08049400);
    wr32(0x08049208, 64);
    int64_t frames = 64;
    memcpy(host.out, &frames, 8);
    memcpy(host.out + 8, &(uint64_t){ 0 }, 8);
    host.out_n = 24;
    CHECK_EQ(lx_alsa_ioctl_with(fake_host, NULL, rl_mem_base(), ioc(1, 'A', 0x50, 12), 0x08049200), 0);
    CHECK_EQ(host.req, ioc(1, 'A', 0x50, 24));
    CHECK_EQ(h64(host.in, 16), 64);
    CHECK_EQ(h64(host.in, 8), (uint64_t)(uintptr_t)at(0x08049400));
}

TEST(alsa_control_values_widen_by_element_type_and_unknown_requests_are_enotty)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    memset(&host, 0, sizeof host);
    CHECK_EQ(lx_alsa_ioctl_with(fake_host, NULL, rl_mem_base(), ioc(3, 'U', 0x7f, 4), 0x08049000), -L_ENOTTY);
    CHECK_EQ(lx_alsa_ioctl_with(fake_host, NULL, rl_mem_base(), ioc(1, 'A', 0x52, 12), 0x08049000), -L_ENOTTY);
    CHECK_EQ(lx_alsa_ioctl_with(fake_host, NULL, rl_mem_base(), ioc(3, 'U', 0x12, 708), 0x08049000) != -L_ENOTTY, true);
    CHECK(lx_alsa_request(ioc(3, 'U', 0x12, 708)));
    CHECK(!lx_alsa_request(0x5413));
    memset(&host, 0, sizeof host);
    CHECK_EQ(lx_alsa_ioctl_with(fake_host, NULL, rl_mem_base(), ioc(2, 'A', 0x00, 4), 0x08049000), 0);
    CHECK_EQ(host.req, ioc(2, 'A', 0x00, 4));
}

TEST(the_interval_timer_calls_take_four_4_byte_longs)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    /* struct itimerval of i386: interval (sec, usec), then value (sec, usec), 32-bit each. */
    wr32(0x08049000, 0);
    wr32(0x08049004, 250000);
    wr32(0x08049008, 30);
    wr32(0x0804900c, 0);
    memset(at(0x08049100), 0xee, 20);
    CHECK_EQ(sys(c, I386_setitimer, 0, 0x08049000, 0x08049100, 0, 0, 0), 0);
    CHECK_EQ(rd32(0x08049100), 0);
    CHECK_EQ(rd32(0x0804910c), 0);
    CHECK_EQ(rd32(0x08049110), 0xeeeeeeeeu);
    memset(at(0x08049200), 0xee, 20);
    CHECK_EQ(sys(c, I386_getitimer, 0, 0x08049200, 0, 0, 0, 0), 0);
    CHECK_EQ(rd32(0x08049200), 0);
    CHECK_EQ(rd32(0x08049204), 250000);
    CHECK(rd32(0x08049208) == 29 || rd32(0x08049208) == 30);
    CHECK(rd32(0x0804920c) < 1000000);
    CHECK_EQ(rd32(0x08049210), 0xeeeeeeeeu);
    memset(at(0x08049000), 0, 16);
    CHECK_EQ(sys(c, I386_setitimer, 0, 0x08049000, 0, 0, 0, 0), 0);
}

TEST(pselect6_takes_4_byte_fd_set_words_and_its_time64_form_a_16_byte_timespec)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    CHECK_EQ(sys(c, I386_pipe, 0x08049000, 0, 0, 0, 0, 0), 0);
    uint32_t fd = rd32(0x08049000), wfd = rd32(0x08049004);
    CHECK(fd < 32);
    put_str(0x08049300, "x");
    CHECK_EQ(sys(c, I386_write, wfd, 0x08049300, 1, 0, 0, 0), 1);
    /* A one-long set: the word after it is not the set's and stays. */
    wr32(0x08049100, 1u << fd);
    wr32(0x08049104, 0xeeeeeeeeu);
    wr32(0x08049200, 0);
    wr32(0x08049204, 0);
    wr32(0x08049208, 0xeeeeeeeeu);
    CHECK_EQ(sys(c, I386_pselect6, fd + 1, 0x08049100, 0, 0, 0x08049200, 0), 1);
    CHECK_EQ(rd32(0x08049100), 1u << fd);
    CHECK_EQ(rd32(0x08049104), 0xeeeeeeeeu);
    /* The time64 form reads a 16-byte timespec: nanoseconds at +8. */
    wr32(0x08049100, 1u << fd);
    memset(at(0x08049200), 0, 16);
    CHECK_EQ(sys(c, I386_pselect6_time64, fd + 1, 0x08049100, 0, 0, 0x08049200, 0), 1);
    wr32(0x08049208, 1000000000u);
    CHECK_EQ(sys(c, I386_pselect6_time64, fd + 1, 0x08049100, 0, 0, 0x08049200, 0), -L_EINVAL);
}

TEST(a_program_that_forwards_a_gpu_api_runs_under_the_window_backend)
{
    rl_linux_program p = prog;
    p.thunk_libs = (const void *const[]){ &z_lib };
    p.thunk_lib_count = 1;
    CHECK(!lx_program_draws(&p));
    p.thunk_libs = (const void *const[]){ &z_lib, &gl_lib };
    p.thunk_lib_count = 2;
    CHECK(lx_program_draws(&p));
    p.thunk_lib_count = 0;
    CHECK(!lx_program_draws(&p));
}

static void *body_thread(void *arg)
{
    rl_ctx *c = arg;
    lx_main_thread_here();
    static int64_t pid;
    pid = sys(c, I386_getpid, 0, 0, 0, 0, 0, 0);
    return &pid;
}

TEST(the_main_guest_thread_runs_on_the_window_backends_body_thread)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    pthread_t t;
    void *r = NULL;
    CHECK_EQ(pthread_create(&t, NULL, body_thread, c), 0);
    pthread_join(t, &r);
    CHECK_EQ(*(int64_t *)r, lx.pid);
}

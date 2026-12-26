/**
 * @file test_sys_a.c
 * @brief BSD calls 0 to 249 through the guest's own system call instruction (svc #0x80 with x16 on arm64, syscall
 * with class 2 in RAX on x86_64), each scenario of sys_a_cases.h in a fresh empty directory, its output lines checked
 * against what the same scenario printed natively on the Mac (sys_a_expect.h, from runtime/tools/macos/sysa_oracle.c
 * on an Apple M2, macOS 26.4.1, 25E253).
 */
#include "mac_priv.h"
#include "mach_vm.h"
#include "runner.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif

static const rl_guest_desc sa_guest = {
    .name = "macos-sys-a-test",
    .page_size = MAC_PAGE,
    .address_bits = MAC_VA_BITS,
    .tick_hz = 1000000000,
};

#if defined(RL_MAC_X64)
#define SA_SCRATCH 0x320000000ull
#else
#define SA_SCRATCH 0x230000000ull
#endif
#define SA_SIZE 0x40000ull

static rl_ctx *sa_ctx;
static char sa_lines[1 << 16];
static size_t sa_used;

static int64_t sc_sys(uint32_t nr, const uint64_t a[6], uint64_t *r1)
{
    rl_ctx *c = sa_ctx;
#if defined(RL_MAC_X64)
    static const int regs[6] = { RL_X64_RDI, RL_X64_RSI, RL_X64_RDX, RL_X64_R10, RL_X64_R8, RL_X64_R9 };
    for (int i = 0; i < 6; i++)
        c->r[regs[i]] = a[i];
    c->r[RL_X64_RAX] = 0x2000000u | nr;
    rl_x64_trap(c, mac.vm.base, RL_X64_TRAP_SYSCALL);
    if (c->cf)
        return -(int64_t)c->r[RL_X64_RAX];
    if (r1)
        *r1 = c->r[RL_X64_RDX];
    return (int64_t)c->r[RL_X64_RAX];
#else
    for (int i = 0; i < 6; i++)
        c->x[i] = a[i];
    c->x[16] = nr;
    rl_svc(c, mac.vm.base, 0x80);
    if (c->nzcv[2])
        return -(int64_t)c->x[0];
    if (r1)
        *r1 = c->x[1];
    return (int64_t)c->x[0];
#endif
}

static uint64_t sc_at(size_t off) { return SA_SCRATCH + off; }
static void sc_put(size_t off, const void *p, size_t n) { rl_vm_kernel_write(&mac.vm, SA_SCRATCH + off, p, n); }
static void sc_get(void *p, size_t off, size_t n) { rl_vm_kernel_read(&mac.vm, p, SA_SCRATCH + off, n); }
static void sc_line(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    sa_used += (size_t)vsnprintf(sa_lines + sa_used, sizeof sa_lines - sa_used, fmt, ap);
    va_end(ap);
    sa_lines[sa_used++] = '\n';
    sa_lines[sa_used] = 0;
}

#ifndef _WIN32
static void sc_mkdir(const char *p) { mkdir(p, 0755); }
static void sc_symlink(const char *t, const char *p) { (void)!symlink(t, p); }
#else
static void sc_mkdir(const char *p) { (void)p; }
static void sc_symlink(const char *t, const char *p) { (void)t; (void)p; }
#endif

#include "sys_a_cases.h"
#include "sys_a_expect.h"

static rl_macos_program sa_prog = { .name = "sys-a", .exec_path = "/relift-sys-a-test-program" };

static bool sa_space(void)
{
    rl_units_reset();
    memset(&mac, 0, sizeof mac);
    mac.prog = &sa_prog;
    mac.heap_next = MAC_HEAP_LO;
    for (int i = 0; i < 3; i++) {
        mac.fds[i].used = true;
        mac.fds[i].host = i;
    }
#if defined(RL_MAC_X64)
    if (rl_core_init(&sa_guest, rl_x64_cpu()) != 0 || rl_vm_init_size(&mac.vm, 4ull << RL_SLOT_SHIFT, 0) != 0)
        return false;
    static const uint16_t used[3] = { MAC_SLOT_LO, MAC_SLOT_NANO, MAC_SLOT_HI };
    if (rl_vm_slots_init(&mac.vm, used, 3) != 0)
        return false;
    rl_set_mem_base(mac.vm.base);
    mac_x64_install();
#else
    if (rl_core_init(&sa_guest, rl_arm64_cpu()) != 0 || rl_vm_init(&mac.vm, MAC_RESERVE_BITS, 0) != 0)
        return false;
    rl_set_mem_base(mac.vm.base);
#endif
    if (rl_vm_set(&mac.vm, SA_SCRATCH, SA_SIZE, RL_VM_RW, 1, RL_VM_FRESH) != 0)
        return false;
    struct rl_thread *t = rl_thread_alloc();
    if (!t)
        return false;
    sa_ctx = t->ctx;
    return true;
}

static void sa_done(void)
{
    rl_thread_free(sa_ctx->thread);
    rl_vm_destroy(&mac.vm);
    rl_units_reset();
}

static void sa_show(const char *want, const char *got)
{
    const char *w = want, *g = got;
    for (int line = 1; *w || *g; line++) {
        const char *we = strchr(w, '\n'), *ge = strchr(g, '\n');
        int wn = we ? (int)(we - w) : (int)strlen(w), gn = ge ? (int)(ge - g) : (int)strlen(g);
        if (wn != gn || memcmp(w, g, (size_t)wn) != 0)
            fprintf(stderr, "  line %d: mac \"%.*s\" relift \"%.*s\"\n", line, wn, w, gn, g);
        w += wn + (we ? 1 : 0);
        g += gn + (ge ? 1 : 0);
    }
}

static int sa_run(const char *name, const char *want)
{
#ifdef _WIN32
    (void)name;
    (void)want;
    return 0;
#else
    for (size_t i = 0; i < sizeof sc_cases / sizeof sc_cases[0]; i++) {
        if (strcmp(sc_cases[i].name, name) != 0)
            continue;
        char here[4096], dir[4096], tmpl[64];
        if (!getcwd(here, sizeof here))
            return 1;
        snprintf(tmpl, sizeof tmpl, "relift-sysa-%s-XXXXXX", name);
        if (!t_mkdtemp(dir, sizeof dir, tmpl) || chdir(dir) != 0)
            return 2;
        mode_t old = umask(022);
        int rc = 3;
        if (sa_space()) {
            sa_used = 0;
            sa_lines[0] = 0;
            sc_cases[i].fn();
            rc = strcmp(sa_lines, want) != 0;
            if (rc)
                sa_show(want, sa_lines);
            sa_done();
        }
        umask(old);
        if (chdir(here) != 0)
            return 4;
        char cmd[4200];
        snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir);
        if (system(cmd) != 0)
            return 5;
        return rc;
    }
    return 6;
#endif
}

#define SA_TEST(n)                                                                                                     \
    TEST(sys_a_##n##_matches_the_mac) { CHECK_EQ(sa_run(#n, sc_expect_##n), 0); }
SC_CASES(SA_TEST)

/** mmap and munmap drop the Mach VM attributes of the pages they replace and an anonymous mmap's VM_MAKE_TAG descriptor
 * sets the user tag, as on the Mac (runtime/tools/macos/vmtagcap.c: after a MAP_FIXED mmap over a range allocated with
 * tag 77, maximum protection read-write and inheritance share, mach_vm_region reports maximum VM_PROT_ALL, inheritance
 * copy and tag 0; VM_MAKE_TAG(240) reports 240; a descriptor with other bits is EINVAL). */
TEST(mmap_and_munmap_reset_the_mach_attributes_and_take_the_tag)
{
    CHECK(sa_space());
    mac_vm_reset();
    uint64_t at = 0, size = 4 * MAC_PAGE;
    CHECK_EQ(mac_vm_allocate(&at, size, 1 | (77 << 24)), 0);
    CHECK_EQ(mac_vm_protect(at, size, true, 3), 0);
    CHECK_EQ(mac_vm_inherit(at, size, 0), 0);
    mac_vm_info vi;
    uint64_t q = at;
    CHECK_EQ(mac_vm_region(&q, 0, &vi), 0);
    CHECK_EQ(vi.max, 3);
    CHECK_EQ(vi.inh, 0);
    CHECK_EQ(vi.tag, 77);
    const uint64_t a[6] = { at, size, 3, 0x1012, (uint64_t)-1, 0 };
    CHECK_EQ(sc_sys(197, a, NULL), (int64_t)at);
    q = at;
    CHECK_EQ(mac_vm_region(&q, 0, &vi), 0);
    CHECK_EQ(q, at);
    CHECK_EQ(vi.max, 7);
    CHECK_EQ(vi.inh, 1);
    CHECK_EQ(vi.tag, 0);
    const uint64_t t[6] = { 0, MAC_PAGE * 2, 3, 0x1002, 240u << 24, 0 };
    int64_t tagged = sc_sys(197, t, NULL);
    CHECK(tagged > 0);
    q = (uint64_t)tagged;
    CHECK_EQ(mac_vm_region(&q, 0, &vi), 0);
    CHECK_EQ(vi.tag, 240);
    const uint64_t bad[6] = { 0, MAC_PAGE, 3, 0x1002, (241u << 24) | 0x12, 0 };
    CHECK_EQ(sc_sys(197, bad, NULL), -22);
    const uint64_t u[6] = { at, size, 0, 0, 0, 0 };
    CHECK_EQ(sc_sys(73, u, NULL), 0);
    q = at;
    int32_t kr = mac_vm_region(&q, 0, &vi);
    CHECK(kr != 0 || q != at);
    sa_done();
}

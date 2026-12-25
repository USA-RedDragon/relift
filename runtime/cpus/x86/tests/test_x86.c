/**
 * @file test_x86.c
 * @brief The IA-32 CPU layer over the core with hand-written lifted
 * functions shaped like the emitter's: the context layout, calls and returns
 * through the guest stack with the return check, a host entry
 * (rl_call_guest), traps through the guest layer's hook, the EFLAGS and
 * FXSAVE forms of the context and the library wrappers' accessors. This
 * binary links the core and the x86 layer only.
 */
#include "x86.h"
#include "runner.h"

#include <string.h>

static const rl_guest_desc test_guest = {
    .name = "x86-test",
    .page_size = 0x1000,
    .address_bits = 32,
    .tick_hz = 1000000000,
};

/** @brief The address the tests' stacks start at. */
#define STACK 0x00008000u

/** @brief The tests' guest memory. */
static uint8_t g_mem[0x10000];

static uint8_t *t_guest(void) { return g_mem; }

static uint32_t pop32(rl_ctx *c, uint8_t *mem)
{
    uint32_t v = rl_ld32(mem, c->r[4]);
    c->r[4] += 4;
    return v;
}

static void push32(rl_ctx *c, uint8_t *mem, uint32_t v)
{
    c->r[4] -= 4;
    rl_st32(mem, c->r[4], v);
}

/** @brief 0x1000: `inc eax; ret`. */
static uint64_t leaf(rl_ctx *c, uint8_t *mem)
{
    c->r[0] += 1;
    return pop32(c, mem);
}

/** @brief 0x1100: `call 0x1000; call 0x1000; ret`, with the return check after each call. */
static uint64_t caller(rl_ctx *c, uint8_t *mem)
{
    push32(c, mem, 0x1105);
    uint64_t rc = rl_indirect(c, 0x1000)(c, mem);
    if (RL_UNLIKELY(rc != 0x1105))
        return rl_x86_ret_elsewhere(c, rc, 0x1100);
    push32(c, mem, 0x110A);
    rc = rl_indirect(c, 0x1000)(c, mem);
    if (RL_UNLIKELY(rc != 0x110A))
        return rl_x86_ret_elsewhere(c, rc, 0x1105);
    return pop32(c, mem);
}

/** @brief 0x1200: pops its return address and jumps to 0x1300 (`add esp, 4; jmp 0x1300`). */
static uint64_t liar(rl_ctx *c, uint8_t *mem)
{
    (void)pop32(c, mem);
    push32(c, mem, 0x1300);
    return pop32(c, mem);
}

/** @brief 0x1280: `call 0x1200`, expecting to come back to 0x1285. */
static uint64_t fooled(rl_ctx *c, uint8_t *mem)
{
    push32(c, mem, 0x1285);
    uint64_t rc = rl_indirect(c, 0x1200)(c, mem);
    if (RL_UNLIKELY(rc != 0x1285))
        return rl_x86_ret_elsewhere(c, rc, 0x1280);
    return rl_guest_fatal(c, "test", "came back to a call the guest left");
}

/** @brief 0x1300: where the liar went: `mov ecx, 0x5a; ret` to the host entry's return address. */
static uint64_t landing(rl_ctx *c, uint8_t *mem)
{
    c->r[1] = 0x5A;
    return pop32(c, mem);
}

/** @brief 0x1600: `exit` of the thread (a system call that ends it). */
static uint64_t thread_exit(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    return (uint64_t)rl_pend_exit_thread(c);
}

static int traps;

/** @brief 0x1400: `int 0x80` then `ret` (the trap's EIP is 0x1402). */
static uint64_t syscall_fn(rl_ctx *c, uint8_t *mem)
{
    rl_x86_eip(c, 0x1402);
    if (rl_x86_trap(c, mem, RL_X86_TRAP_INT80) != RL_OK)
        return RL_PENDING;
    return pop32(c, mem);
}

static int trap_hook(rl_ctx *c, uint8_t *mem, uint32_t code)
{
    (void)mem;
    traps++;
    if (code == RL_X86_TRAP_INT80 && c->pc == 0x1402)
        c->r[0] = 0x1234;
    return RL_OK;
}

/** @brief 0x1500: a guest callback `cdecl int f(int a, int b)`: eax = a - b, edx = 7. */
static uint64_t callback(rl_ctx *c, uint8_t *mem)
{
    c->r[0] = rl_ld32(mem, c->r[4] + 4) - rl_ld32(mem, c->r[4] + 8);
    c->r[2] = 7;
    return pop32(c, mem);
}

static const rl_fn_entry fns[] = {
    {0x1000, 2, 0, leaf},    {0x1100, 11, 0, caller},     {0x1200, 8, 0, liar},
    {0x1280, 5, 0, fooled},  {0x1300, 6, 0, landing},     {0x1400, 3, 0, syscall_fn},
    {0x1500, 8, 0, callback}, {0x1600, 2, 0, thread_exit},
};

static rl_ctx *boot(void)
{
    if (rl_core_init(&test_guest, rl_x86_cpu()) != 0)
        return NULL;
    rl_units_reset();
    static rl_unit u;
    memset(&u, 0, sizeof u);
    u.abi_version = RL_ABI_VERSION;
    u.ctx_size = sizeof(rl_ctx);
    u.fn_count = (uint32_t)(sizeof fns / sizeof fns[0]);
    u.fns = fns;
    u.name = "x86-test";
    const rl_unit *list[] = {&u};
    if (rl_units_register(list, 1) != 0)
        return NULL;
    struct rl_thread *t = rl_thread_alloc();
    if (!t)
        return NULL;
    rl_thread_bind(t);
    t->ctx->r[4] = STACK;
    traps = 0;
    rl_x86_set_trap_hook(trap_hook);
    return t->ctx;
}

/** @brief Pushes the host entry's return address, as a caller of rl_call_guest does. */
static void enter(rl_ctx *c, uint32_t ra) { push32(c, t_guest(), ra); }

#if defined(__x86_64__) || defined(__i386__)
#include <cpuid.h>

TEST(cpuid_gives_the_hosts_vendor_and_only_the_lifted_features)
{
    unsigned a, b, c, d;
    __cpuid(0, a, b, c, d);
    CHECK_EQ(rl_x86_cpuid(0, 0, 1, 0, 0), b);
    CHECK_EQ(rl_x86_cpuid(0, 0, 3, 0, 0), d);
    CHECK_EQ(rl_x86_cpuid(0, 0, 2, 0, 0), c);
    uint32_t lifted = (1u << 0) | (1u << 4) | (1u << 8) | (1u << 15) | (1u << 23) | (1u << 24) | (1u << 25);
    uint32_t lifted_ecx = (1u << 0) | (1u << 9) | (1u << 19);
    uint32_t edx = rl_x86_cpuid(1, 0, 3, lifted, lifted_ecx);
    __cpuid(1, a, b, c, d);
    CHECK_EQ(edx, d & lifted);
    CHECK_EQ(edx & ~lifted, 0);
    CHECK_EQ(rl_x86_cpuid(1, 0, 2, lifted, 0), 0);
    CHECK_EQ(rl_x86_cpuid(1, 0, 2, lifted, lifted_ecx), c & lifted_ecx);
    CHECK_EQ(rl_x86_cpuid(1, 0, 0, lifted, lifted_ecx), a);
    CHECK_EQ(rl_x86_cpuid(7, 0, 1, lifted, lifted_ecx), 0);
    CHECK_EQ((rl_x86_cpuid(0x80000001u, 0, 3, lifted, lifted_ecx) & ~lifted), 0);
}
#endif

TEST(x86_descriptor_matches_the_context)
{
    const rl_cpu_desc *d = rl_x86_cpu();
    CHECK_EQ(d->ctx_size, sizeof(rl_ctx));
    CHECK_EQ(d->common_offset, offsetof(rl_ctx, pend));
    CHECK_EQ(d->time_offset, offsetof(rl_ctx, time));
    CHECK_EQ(d->code_shift, 0);
    rl_ctx *c = boot();
    CHECK(c != NULL);
    CHECK_EQ(c->mxcsr, 0x1F80);
    CHECK_EQ(c->fcw, 0x037F);
    CHECK_EQ(c->ftw, 0xFFFF);
    CHECK_EQ(rl_x86_eflags(c), 0x202);
}

TEST(x86_calls_return_through_the_guest_stack)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    enter(c, 0x9000);
    CHECK_EQ(rl_call_guest(c, t_guest(), 0x1100), RL_OK);
    CHECK_EQ(c->r[0], 2);
    CHECK_EQ(c->r[4], STACK);
    CHECK_EQ(c->pc, 0x9000);
}

TEST(x86_a_return_elsewhere_goes_on_through_dispatch)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    enter(c, 0x9000);
    CHECK_EQ(rl_call_guest(c, t_guest(), 0x1280), RL_OK);
    CHECK_EQ(c->r[1], 0x5A);
    CHECK_EQ(c->r[4], STACK);
}

TEST(x86_traps_go_to_the_guest_layer_with_eip)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    enter(c, 0x9000);
    CHECK_EQ(rl_call_guest(c, t_guest(), 0x1400), RL_OK);
    CHECK_EQ(traps, 1);
    CHECK_EQ(c->r[0], 0x1234);
}

TEST(x86_eflags_round_trip_through_the_flag_bytes)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    rl_x86_set_eflags(c, 0x00244ED7u);
    CHECK_EQ(rl_x86_eflags(c), 0x00244ED7u);
    CHECK_EQ(c->cf, 1);
    CHECK_EQ(c->zf, 1);
    CHECK_EQ(c->df, 1);
    CHECK_EQ(c->of, 1);
    CHECK_EQ(c->ac, 1);
    CHECK_EQ(c->tf, 0);
    CHECK_EQ(c->id, 1);
}

TEST(x86_regs_round_trip)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    rl_x86_regs r;
    rl_x86_regs_get(c, &r);
    r.eax = 1;
    r.edi = 8;
    r.eip = 0x4000;
    r.eflags = 0x203;
    r.gs = 0x63;
    r.gs_base = 0x7000;
    r.tls_base[0] = 0x7000;
    r.tls_used = 1;
    rl_x86_regs_set(c, &r);
    rl_x86_regs q;
    rl_x86_regs_get(c, &q);
    CHECK(memcmp(&r, &q, sizeof r) == 0);
    CHECK_EQ(c->gs_base, 0x7000);
    CHECK_EQ(c->pc, 0x4000);
}

TEST(x86_fxsave_image_orders_the_stack_from_top_and_abridges_tags)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    static const uint8_t one[10] = {0, 0, 0, 0, 0, 0, 0, 0x80, 0xFF, 0x3F};
    static const uint8_t zero[10] = {0};
    tg_i386_push_x87(c, one);
    tg_i386_push_x87(c, zero);
    CHECK_EQ(c->fsw >> 11 & 7, 6);
    CHECK_EQ(c->ftw, 0x1FFF);
    c->xmm[3] = (rl_u128)0x1122334455667788ull << 64 | 0x99;
    uint8_t fx[512];
    rl_x86_fx_get(c, fx);
    CHECK_EQ(fx[4], 0xC0);
    CHECK(memcmp(fx + 32, zero, 10) == 0);
    CHECK(memcmp(fx + 48, one, 10) == 0);
    CHECK_EQ(fx[160 + 48], 0x99);
    CHECK_EQ(fx[24], 0x80);
    rl_ctx *d = c;
    uint16_t ftw = d->ftw;
    d->ftw = 0;
    memset(d->st, 0, sizeof d->st);
    rl_x86_fx_set(d, fx);
    CHECK_EQ(d->ftw, ftw);
    CHECK(memcmp(&d->st[7], one, 10) == 0);
}

TEST(x86_wrappers_call_guest_functions_and_pop_returns)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint32_t slots[2] = {50, 8};
    uint32_t edx = 0;
    CHECK_EQ(tg_i386_call_guest(c, t_guest(), 0x1500, slots, 2, &edx), 42);
    CHECK_EQ(edx, 7);
    CHECK_EQ(c->r[4], STACK);
    CHECK_EQ(tg_i386_esp(c), STACK);
    push32(c, t_guest(), 0x2222);
    push32(c, t_guest(), 0x1111);
    CHECK_EQ(tg_i386_return(c, t_guest(), 4), 0x1111);
    CHECK_EQ(c->r[4], STACK);
    tg_i386_set_eax(c, 3);
    tg_i386_set_edx(c, 4);
    CHECK_EQ(c->r[0], 3);
    CHECK_EQ(c->r[2], 4);
}

#define STR(kind, rep, size) ((kind) | (rep) << 4 | (size) << 8)

TEST(x86_rep_movs_copies_byte_by_byte_so_an_overlap_repeats_the_pattern)
{
    memcpy(g_mem + 0x100, "abc", 3);
    CHECK_EQ(rl_x86_str(g_mem, STR(0, 1, 1), 0x100, 0x101, 5, 0, 0), 5);
    CHECK(memcmp(g_mem + 0x100, "aaaaaa", 6) == 0);
    memcpy(g_mem + 0x200, "12345678", 8);
    CHECK_EQ(rl_x86_str(g_mem, STR(0, 1, 4), 0x200, 0x300, 2, 0, 0), 2);
    CHECK(memcmp(g_mem + 0x300, "12345678", 8) == 0);
    memcpy(g_mem + 0x400, "xyz", 3);
    CHECK_EQ(rl_x86_str(g_mem, STR(0, 1, 1), 0x402, 0x412, 3, 0, 1), 3);
    CHECK(memcmp(g_mem + 0x410, "xyz", 3) == 0);
    CHECK_EQ(rl_x86_str(g_mem, STR(0, 1, 1), 0x400, 0x500, 0, 0, 0), 0);
    CHECK_EQ(rl_x86_str(g_mem, STR(0, 0, 1), 0x400, 0x500, 0, 0, 0), 1);
    CHECK_EQ(g_mem[0x500], 'x');
}

TEST(x86_rep_stos_and_lods_use_the_size_and_merge_into_eax)
{
    memset(g_mem + 0x600, 0, 16);
    CHECK_EQ(rl_x86_str(g_mem, STR(1, 1, 2), 0, 0x600, 3, 0xdead1234, 0), 3);
    CHECK_EQ(g_mem[0x600], 0x34);
    CHECK_EQ(g_mem[0x605], 0x12);
    CHECK_EQ(g_mem[0x606], 0);
    memcpy(g_mem + 0x700, "\x11\x22\x33\x44", 4);
    CHECK_EQ(rl_x86_str(g_mem, STR(2, 1, 1), 0x700, 0, 3, 0, 0), 3);
    CHECK_EQ(rl_x86_strv(g_mem, STR(2, 1, 1), 0x700, 0, 3, 0xaabbccdd, 0), 0xaabbcc33u);
    CHECK_EQ(rl_x86_strv(g_mem, STR(2, 1, 4), 0x700, 0, 1, 0, 0), 0x44332211u);
    CHECK_EQ(rl_x86_strv(g_mem, STR(2, 1, 4), 0x700, 0, 0, 0x55, 0), 0x55);
}

TEST(x86_repe_cmps_and_repne_scas_stop_where_the_cpu_stops_and_give_its_flags)
{
    memcpy(g_mem + 0x800, "hello", 5);
    memcpy(g_mem + 0x900, "help!", 5);
    uint32_t n = rl_x86_str(g_mem, STR(3, 1, 1), 0x800, 0x900, 5, 0, 0);
    CHECK_EQ(n, 4);
    uint32_t fl = rl_x86_strv(g_mem, STR(3, 1, 1), 0x800, 0x900, n, 0, 0);
    CHECK_EQ(fl & 0x40, 0);
    CHECK_EQ(fl & 1, 1);
    CHECK_EQ(fl & 0x80, 0x80);
    CHECK_EQ(rl_x86_str(g_mem, STR(3, 1, 1), 0x800, 0x800, 5, 0, 0), 5);
    CHECK_EQ(rl_x86_strv(g_mem, STR(3, 1, 1), 0x800, 0x800, 5, 0, 0) & 0x40, 0x40);
    CHECK_EQ(rl_x86_str(g_mem, STR(4, 2, 1), 0, 0x800, 9, 'l', 0), 3);
    CHECK_EQ(rl_x86_strv(g_mem, STR(4, 2, 1), 0, 0x800, 3, 'l', 0) & 0x40, 0x40);
    CHECK_EQ(rl_x86_str(g_mem, STR(4, 2, 1), 0, 0x800, 2, 'z', 0), 2);
}

TEST(x86_a_thread_start_has_no_return_address)
{
    // A new thread's stack top holds a stale word (here 0x1300, as a reused Go stack holds old return addresses), and
    // 0x1280 gets to 0x1300 through dispatch: a thread start is not a call, so that is no return; the thread runs on
    // (0x1300 twice, then its exit).
    rl_ctx *c = boot();
    CHECK(c != NULL);
    push32(c, t_guest(), 0x1600);
    push32(c, t_guest(), 0x1300);
    CHECK_EQ(rl_x86_start_guest(c, t_guest(), 0x1280), RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_THREAD);
    CHECK_EQ(c->r[1], 0x5A);
    CHECK_EQ(c->entry_set, 0);
}

static uint32_t t_port_in(rl_ctx *c, uint16_t port, unsigned bits)
{
    (void)c;
    return (uint32_t)port << 8 | bits;
}

static uint64_t t_sys(rl_ctx *c, uint8_t *mem, unsigned op, uint64_t a, uint64_t b)
{
    (void)c;
    (void)mem;
    return op == RL_X86_SYS_READ_CR ? a + b + 0x10 : 0;
}

TEST(x86_system_instructions_stop_without_hooks_and_reach_the_installed_ones)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    rl_x86_set_sys_hooks(NULL);
    CHECK_EQ(rl_x86_port_in(c, 0x60, 8), 0);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
    c = boot();
    CHECK(c != NULL);
    rl_x86_sys_hooks h = { .port_in = t_port_in, .sys = t_sys };
    rl_x86_set_sys_hooks(&h);
    CHECK_EQ(rl_x86_port_in(c, 0xCF8, 32), 0xCF820u);
    CHECK_EQ(rl_x86_sys(c, t_guest(), RL_X86_SYS_READ_CR, 3, 0), 0x13u);
    CHECK_EQ(c->pend.kind, RL_PEND_NONE);
    rl_x86_rdmsr(c, 0x10);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
    rl_x86_set_sys_hooks(NULL);
}

TEST(x86_ordered_loads_and_stores_round_trip_at_every_size_and_alignment)
{
    for (unsigned size = 1; size <= 8; size <<= 1) {
        for (unsigned off = 0; off < 8; off++) {
            uint32_t a = 0x3000 + off;
            uint64_t v = 0x1122334455667788ull >> (64 - 8 * size);
            memset(g_mem + 0x3000, 0xEE, 32);
            rl_stlr(g_mem, a, size, v);
            CHECK_EQ(rl_ldar(g_mem, a, size), v);
            CHECK_EQ(rl_ldapr(g_mem, a, size), v);
            CHECK_EQ(g_mem[a + size], 0xEE);
        }
    }
    rl_stlr(g_mem, 0x3100, 4, 0xAABBCCDDu);
    CHECK_EQ(rl_ld32(g_mem, 0x3100), 0xAABBCCDDu);
    CHECK_EQ(g_mem[0x3100], 0xDD);
    CHECK_EQ(rl_ldar(g_mem, 0x3101, 2), 0xBBCCu);
}

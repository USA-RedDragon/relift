/**
 * @file test_mach_exc_x64.c
 * @brief Mach exceptions of an x86_64 process as Rosetta raises them on the Mac (oracle exc1.c built -arch x86_64 on
 * Mac14,3, macOS 26.4.1): INT3 is EXC_BREAKPOINT with EXC_I386_BPT and the pc after it, UD2 EXC_BAD_INSTRUCTION with
 * EXC_I386_INVOP, a divide error EXC_ARITHMETIC with EXC_I386_DIV; a state reply moves rip; the protected behaviors
 * are refused; failures fall from the thread's port to the task's and on to SIGTRAP, SIGILL and SIGFPE.
 */
#define mt_scratch exc_x64_scratch
#include "../exc_test.h"
#include "x64.h"

static const rl_guest_desc x64_guest = {
    .name = "macos-x64-exc",
    .page_size = MAC_PAGE,
    .address_bits = MAC_VA_BITS,
    .tick_hz = 1000000000,
};

static uint64_t g_mem;

uint64_t mt_scratch(void) { return g_mem; }

static rl_ctx *g_c;

#define PC UINT64_C(0x100001230)
#define TRAMP UINT64_C(0x100009000)
#define CATCHER UINT64_C(0x100008000)

static struct rl_thread *space(void)
{
    rl_units_reset();
    memset(&mac, 0, sizeof mac);
    mac.heap_next = MAC_HEAP_LO;
    g_mem = 0;
    g_c = NULL;
    if (rl_core_init(&x64_guest, rl_x64_cpu()) != 0)
        return NULL;
    static const uint16_t used[3] = { MAC_SLOT_LO, MAC_SLOT_NANO, MAC_SLOT_HI };
    if (rl_vm_init_size(&mac.vm, 4ull << RL_SLOT_SHIFT, 0) != 0 || rl_vm_slots_init(&mac.vm, used, 3) != 0)
        return NULL;
    rl_set_mem_base(mac.vm.base);
    if (rl_vm_set(&mac.vm, 0x250000000ull, 8 * MAC_PAGE, RL_VM_RW, 1, RL_VM_FRESH) != 0)
        return NULL;
    g_mem = 0x250000000ull;
    mac_ipc_reset();
    mac_x64_install();
    struct rl_thread *t = rl_thread_alloc();
    if (!t)
        return NULL;
    rl_thread_bind(t);
    g_c = t->ctx;
    msg m;
    EMPTY(&m, MAC_NAME_TASK);
    EXPECT(mt_send(g_c, &m, 3402, sizeof m.w), 0u);
    return t;
}

static void done(struct rl_thread *t)
{
    mac_ipc_reset();
    rl_thread_bind(NULL);
    rl_thread_free(t);
    rl_vm_destroy(&mac.vm);
    rl_units_reset();
}

#define SPACE()                                                                                                        \
    struct rl_thread *t = space();                                                                                     \
    CHECK(t != NULL)

static void at(uint64_t pc)
{
    rl_x64_regs r;
    rl_x64_regs_get(g_c, &r);
    r.r[RL_X64_RAX] = 0x1111;
    r.r[RL_X64_RSP] = g_mem + 8 * MAC_PAGE - 0x100;
    rl_x64_regs_set(g_c, &r);
    g_c->pc = pc;
    rl_common(g_c)->pend.kind = RL_PEND_NONE;
}

static uint64_t resumed(void)
{
    uint64_t pc = rl_common(g_c)->pend.kind == RL_PEND_REDIRECT ? rl_common(g_c)->pend.pc : 0;
    rl_common(g_c)->pend.kind = RL_PEND_NONE;
    return pc;
}

static bool handler(exc_handler *h, int32_t a, int32_t b)
{
    memset(h, 0, sizeof *h);
    h->port = mt_port();
    h->ret[0] = a;
    h->ret[1] = h->ret[2] = h->ret[3] = b;
    h->new_pc = PC + 0x10;
    h->new_x0 = 0x5555;
    return h->port && exc_start(h);
}

static int trap(uint32_t code) { return rl_x64_trap(g_c, mac.vm.base, code); }

TEST(x86_64_int3_ud2_and_divide_error_raise_rosettas_codes)
{
    SPACE();
    exc_handler h;
    CHECK(handler(&h, 0, 0));
    CHECK_EQ(exc_set(g_c, MAC_NAME_TASK, 3413, h.port, 0x1bfe, 0x80000001u, 4), 0);
    at(PC + 1);
    CHECK_EQ(trap(0x203), RL_PENDING);
    CHECK_EQ(resumed(), PC + 1);
    at(PC);
    CHECK_EQ(trap(0x106), RL_PENDING);
    CHECK_EQ(resumed(), PC);
    at(PC);
    CHECK_EQ(trap(0x100), RL_PENDING);
    CHECK_EQ(resumed(), PC);
    CHECK_EQ(atomic_load(&h.count), 3);
    static const uint32_t want[3][2] = { { 6, 2 }, { 2, 1 }, { 3, 1 } };
    for (int i = 0; i < 3; i++) {
        const exc_seen *s = &h.seen[i];
        CHECK_EQ(s->w[0], 0x80001112u);
        CHECK_EQ(s->w[1], 84u);
        CHECK_EQ(s->w[5], 2405u);
        CHECK_EQ(s->w[15], want[i][0]);
        CHECK_EQ(s->w[16], 2u);
        CHECK_EQ(s->w[17], want[i][1]);
        CHECK_EQ(s->w[19], 0u);
        CHECK_EQ(s->w[20], 0u);
    }
    exc_stop(&h);
    done(t);
}

TEST(x86_64_state_behaviors_carry_thread_state_64_and_move_rip)
{
    SPACE();
    static const struct {
        uint32_t behavior, id, bits, size;
    } want[] = { { 2, 2402, 0x1112u, 224 },
                 { 0x80000002u, 2406, 0x1112u, 232 },
                 { 3, 2403, 0x80001112u, 252 },
                 { 0x80000003u, 2407, 0x80001112u, 260 } };
    for (unsigned i = 0; i < 4; i++) {
        exc_handler h;
        CHECK(handler(&h, 0, 0));
        CHECK_EQ(exc_set(g_c, MAC_NAME_TASK, 3413, h.port, 0x1bfe, want[i].behavior, 4), 0);
        at(PC + 1);
        CHECK_EQ(trap(0x203), RL_PENDING);
        CHECK_EQ(resumed(), PC + 0x10);
        rl_x64_regs r;
        rl_x64_regs_get(g_c, &r);
        CHECK_EQ(r.r[RL_X64_RAX], 0x5555u);
        const exc_seen *s = &h.seen[0];
        CHECK_EQ(s->w[0], want[i].bits);
        CHECK_EQ(s->w[1], want[i].size);
        CHECK_EQ(s->w[5], want[i].id);
        uint32_t off = (want[i].bits & 0x80000000u) ? 52 : 24;
        off += 8 + 8 + (want[i].id >= 2405 ? 16 : 8);
        CHECK_EQ(s->w[off / 4], 4u);
        CHECK_EQ(s->w[off / 4 + 1], 42u);
        const uint32_t *st = &s->w[off / 4 + 2];
        CHECK_EQ(st[0], 0x1111u);
        CHECK_EQ((uint64_t)st[32] | (uint64_t)st[33] << 32, PC + 1);
        CHECK_EQ(st[34] & 0x202u, 0x202u);
        CHECK_EQ(st[36], 0x2bu);
        CHECK_EQ(exc_set(g_c, MAC_NAME_TASK, 3413, 0, 0x1bfe, 1, 0), 0);
        exc_stop(&h);
    }
    uint32_t p = mt_port();
    CHECK_EQ(exc_set(g_c, MAC_NAME_TASK, 3413, p, 0x1bfe, 0x80000004u, 4), 4);
    CHECK_EQ(exc_set(g_c, MAC_NAME_TASK, 3413, p, 0x1bfe, 0x80000005u, 4), 4);
    done(t);
}

static void catch_signal(int sig)
{
    uint64_t a0 = g_mem + 0x6000;
    uint8_t sa[24] = { 0 };
    uint64_t h = CATCHER, tr = TRAMP;
    uint32_t flags = 0x40;
    memcpy(sa, &h, 8);
    memcpy(sa + 8, &tr, 8);
    memcpy(sa + 20, &flags, 4);
    memcpy(mac_host(a0), sa, sizeof sa);
    uint64_t a[8] = { (uint64_t)sig, a0, 0 };
    uint64_t r[2];
    EXPECT(mac_signal_call(g_c, 46, a, r), 0);
}

static void check_siginfo(int sig, int32_t code, uint64_t addr, uint32_t trapno)
{
    CHECK_EQ(rl_common(g_c)->pend.pc, TRAMP);
    rl_x64_regs r;
    rl_x64_regs_get(g_c, &r);
    CHECK_EQ(r.r[RL_X64_RDX], (uint64_t)sig);
    uint32_t si[8];
    memcpy(si, mac_host(r.r[RL_X64_RCX]), sizeof si);
    CHECK_EQ(si[0], (uint32_t)sig);
    CHECK_EQ(si[2], (uint32_t)code);
    CHECK_EQ((uint64_t)si[6] | (uint64_t)si[7] << 32, addr);
    uint64_t mctx;
    memcpy(&mctx, mac_host(r.r[RL_X64_R8] + 48), 8);
    CHECK_EQ(*(uint8_t *)mac_host(mctx), trapno);
    rl_common(g_c)->pend.kind = RL_PEND_NONE;
}

TEST(x86_64_thread_port_first_then_task_then_the_signal)
{
    SPACE();
    exc_handler th, tk;
    CHECK(handler(&th, 5, 5));
    CHECK(handler(&tk, 0, 5));
    CHECK_EQ(exc_set(g_c, MAC_NAME_THREAD, 3613, th.port, 0x1bfe, 0x80000002u, 4), 0);
    CHECK_EQ(exc_set(g_c, MAC_NAME_TASK, 3413, tk.port, 0x1bfe, 0x80000001u, 4), 0);
    at(PC + 1);
    CHECK_EQ(trap(0x203), RL_PENDING);
    CHECK_EQ(resumed(), PC + 1);
    CHECK_EQ(atomic_load(&th.count), 1);
    CHECK_EQ(atomic_load(&tk.count), 1);
    at(PC + 1);
    CHECK_EQ(mac_x64_fault(g_c, 3, true), -1);
    CHECK_EQ(atomic_load(&th.count), 2);
    CHECK_EQ(atomic_load(&tk.count), 2);
    catch_signal(5);
    catch_signal(4);
    catch_signal(8);
    at(PC + 1);
    CHECK_EQ(trap(0x203), RL_PENDING);
    check_siginfo(5, 1, PC + 1, 3);
    mac.signal_mask = 0;
    at(PC);
    CHECK_EQ(trap(0x106), RL_PENDING);
    check_siginfo(4, 1, PC, 6);
    mac.signal_mask = 0;
    at(PC);
    CHECK_EQ(trap(0x100), RL_PENDING);
    check_siginfo(8, 7, PC, 0);
    exc_stop(&th);
    exc_stop(&tk);
    done(t);
}

RL_TEXT_BOUNDS_DECLARE();
RL_TEXT_BOUNDS_DEFINE()

#define F_LOAD UINT64_C(0x100002000)
#define F_STORE UINT64_C(0x100002100)
#define F_AFTER UINT64_C(0x100003000)
#define RO_PAGE UINT64_C(0x260000000)
#define HOLE UINT64_C(0x268000010)

static int g_after, g_tramp;
static uint32_t g_si[8], g_es[4];

__attribute__((noinline)) RL_TEXT RL_LIFTED(lift_load);
__attribute__((noinline)) RL_TEXT RL_LIFTED(lift_store);
__attribute__((noinline)) RL_TEXT RL_LIFTED(lift_after);
__attribute__((noinline)) RL_TEXT RL_LIFTED(lift_tramp);

RL_LIFTED(lift_load)
{
    *(volatile uint64_t *)&c->r[RL_X64_RAX] = 0x77;
    uint64_t v;
    (void)mem;
    memcpy(&v, mac_host(c->r[RL_X64_RDI]), 8);
    c->r[RL_X64_RAX] = v;
    rl_pend_exit_thread(c);
    return RL_PENDING;
}

RL_LIFTED(lift_store)
{
    c->r[RL_X64_RAX] = 0x78;
    (void)mem;
    *(volatile uint64_t *)(void *)mac_host(c->r[RL_X64_RDI]) = 1;
    rl_pend_exit_thread(c);
    return RL_PENDING;
}

RL_LIFTED(lift_after)
{
    (void)mem;
    g_after++;
    c->r[RL_X64_RAX] = 0x99;
    rl_pend_exit_thread(c);
    return RL_PENDING;
}

RL_LIFTED(lift_tramp)
{
    g_tramp++;
    (void)mem;
    memcpy(g_si, mac_host(c->r[RL_X64_RCX]), sizeof g_si);
    uint64_t mc;
    memcpy(&mc, mac_host(c->r[RL_X64_R8] + 48), 8);
    memcpy(g_es, mac_host(mc), sizeof g_es);
    rl_pend_exit_thread(c);
    return RL_PENDING;
}

static const rl_fn_info g_lift_info[] = {
    { F_LOAD, F_LOAD, 0x100, 0, lift_load, "lift_load", NULL },
    { F_STORE, F_STORE, 0x100, 0, lift_store, "lift_store", NULL },
    { F_AFTER, F_AFTER, 0x100, 0, lift_after, "lift_after", NULL },
    { TRAMP, TRAMP, 0x100, 0, lift_tramp, "lift_tramp", NULL },
};

static rl_fn_map g_lift_map = {
    .version = RL_FN_MAP_VERSION,
    .count = sizeof g_lift_info / sizeof g_lift_info[0],
    .fns = g_lift_info,
    .module = "exc-test",
    .shard = "exc-test-0",
};

static const rl_fn_entry g_lift_fns[] = {
    { F_LOAD, 0x100, 0, lift_load },
    { F_STORE, 0x100, 0, lift_store },
    { F_AFTER, 0x100, 0, lift_after },
    { TRAMP, 0x100, 0, lift_tramp },
};

static bool lifted(void)
{
    static rl_unit u;
    static const rl_fn_map *maps[1];
    g_lift_map.text_lo = RL_TEXT_LO;
    g_lift_map.text_hi = RL_TEXT_HI;
    maps[0] = &g_lift_map;
    memset(&u, 0, sizeof u);
    u.abi_version = RL_ABI_VERSION;
    u.ctx_size = sizeof(rl_ctx);
    u.fn_count = sizeof g_lift_fns / sizeof g_lift_fns[0];
    u.fns = g_lift_fns;
    u.map_count = 1;
    u.maps = maps;
    u.name = "exc-test";
    const rl_unit *list[] = { &u };
    static const uint64_t ranges[2] = { UINT64_C(0x100000000), UINT64_C(0x100010000) };
    if (rl_units_register_windows(ranges, 1, list, 1, NULL) != 0)
        return false;
    rl_dispatch_view(g_c);
    rl_fault_install(&mac.vm);
    mac_exc_install();
    if (rl_vm_set(&mac.vm, RO_PAGE, MAC_PAGE, RL_VM_R, 1, RL_VM_FRESH) != 0)
        return false;
    g_after = g_tramp = 0;
    return true;
}

static int run_first(rl_ctx *c, uint64_t pc) { return rl_x64_start_guest(c, mac.vm.base, pc); }

static int run_at(uint64_t fn, uint64_t addr)
{
    at(fn);
    rl_x64_regs r;
    rl_x64_regs_get(g_c, &r);
    r.r[RL_X64_RDI] = addr;
    rl_x64_regs_set(g_c, &r);
    return mac_exc_run(g_c, fn, run_first);
}

static uint32_t thread_ended(int rc)
{
    uint32_t k = rc == RL_PENDING ? rl_common(g_c)->pend.kind : 100u + (uint32_t)rc;
    rl_common(g_c)->pend.kind = RL_PEND_NONE;
    return k;
}

TEST(x86_64_memory_faults_raise_exc_bad_access_as_rosetta_does)
{
    SPACE();
    CHECK(lifted());
    exc_handler h;
    CHECK(handler(&h, 0, 0));
    h.new_pc = F_AFTER;
    CHECK_EQ(exc_set(g_c, MAC_NAME_TASK, 3413, h.port, 0x2, 0x80000002u, 4), 0);
    CHECK_EQ(thread_ended(run_at(F_LOAD, HOLE)), (uint32_t)RL_PEND_EXIT_THREAD);
    CHECK_EQ(g_after, 1);
    CHECK_EQ(atomic_load(&h.count), 1);
    const exc_seen *s = &h.seen[0];
    CHECK_EQ(s->w[5], 2406u);
    CHECK_EQ(s->w[1], 232u);
    CHECK_EQ(s->w[8], 1u);
    CHECK_EQ((uint64_t)s->w[10] | (uint64_t)s->w[11] << 32, 1u);
    CHECK_EQ((uint64_t)s->w[12] | (uint64_t)s->w[13] << 32, (uint64_t)HOLE);
    CHECK_EQ(s->w[14], 4u);
    CHECK_EQ(s->w[15], 42u);
    CHECK_EQ((uint64_t)s->w[16 + 32] | (uint64_t)s->w[16 + 33] << 32, (uint64_t)F_LOAD);
    CHECK_EQ(s->w[16], 0x77u);
    CHECK_EQ(exc_set(g_c, MAC_NAME_TASK, 3413, h.port, 0x2, 0x80000003u, 6), 0);
    int rc = run_at(F_STORE, RO_PAGE + 16);
    CHECK_EQ(rc, RL_PENDING);
    CHECK_EQ(rl_common(g_c)->pend.kind, (uint32_t)RL_PEND_EXIT_PROCESS);
    rl_common(g_c)->pend.kind = RL_PEND_NONE;
    s = &h.seen[1];
    CHECK_EQ(s->w[5], 2407u);
    CHECK_EQ(s->w[1], 108u);
    CHECK_EQ((uint64_t)s->w[17] | (uint64_t)s->w[18] << 32, 2u);
    CHECK_EQ((uint64_t)s->w[19] | (uint64_t)s->w[20] << 32, (uint64_t)RO_PAGE + 16);
    CHECK_EQ(s->w[21], 6u);
    CHECK_EQ(s->w[22], 4u);
    CHECK_EQ(s->w[23], 14u);
    CHECK_EQ(s->w[24], 6u);
    CHECK_EQ((uint64_t)s->w[25] | (uint64_t)s->w[26] << 32, (uint64_t)RO_PAGE + 16);
    exc_stop(&h);
    done(t);
}

TEST(x86_64_unanswered_memory_faults_are_rosettas_signals)
{
    SPACE();
    CHECK(lifted());
    catch_signal(11);
    catch_signal(10);
    mac.signal_mask = 0;
    CHECK_EQ(thread_ended(run_at(F_LOAD, HOLE)), (uint32_t)RL_PEND_EXIT_THREAD);
    CHECK_EQ(g_tramp, 1);
    CHECK_EQ(g_si[0], 11u);
    CHECK_EQ(g_si[2], 1u);
    CHECK_EQ((uint64_t)g_si[6] | (uint64_t)g_si[7] << 32, (uint64_t)HOLE);
    CHECK_EQ(g_es[0] & 0xffu, 14u);
    CHECK_EQ(g_es[1], 4u);
    CHECK_EQ((uint64_t)g_es[2] | (uint64_t)g_es[3] << 32, (uint64_t)HOLE);
    mac_sigframe_clear();
    mac.signal_mask = 0;
    CHECK_EQ(thread_ended(run_at(F_STORE, RO_PAGE + 8)), (uint32_t)RL_PEND_EXIT_THREAD);
    CHECK_EQ(g_tramp, 2);
    CHECK_EQ(g_si[0], 10u);
    CHECK_EQ(g_si[2], 2u);
    CHECK_EQ(g_es[1], 6u);
    mac_sigframe_clear();
    mac.signal_mask = 0;
    done(t);
}

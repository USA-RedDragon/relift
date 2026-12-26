/**
 * @file test_mach_exc.c
 * @brief Mach exceptions of an arm64 process against what the Mac sends (oracle exc1.c on Mac14,3, macOS 26.4.1): the
 * upcall each behavior names with its header, ports, codes and state, a state reply moving the pc, failures falling
 * from the thread's port to the task's and on to the BSD signal with the Mac's si_code and si_addr, mask filtering,
 * a dead port and a destroyed reply right.
 */
#include "exc_test.h"
#include "mhost.h"

static rl_ctx *g_c;

#define PC UINT64_C(0x100001230)
#define TRAMP UINT64_C(0x100009000)
#define CATCHER UINT64_C(0x100008000)

static struct rl_thread *begin_thread(void)
{
    mac_ipc_reset();
    if (!mt_scratch())
        return NULL;
    struct rl_thread *t = rl_thread_alloc();
    if (!t)
        return NULL;
    rl_thread_bind(t);
    g_c = t->ctx;
    g_c->pc = PC;
    g_c->sp = mt_scratch() + 4 * MAC_PAGE - 0x100;
    g_c->x[0] = 0x1111;
    msg m;
    EMPTY(&m, MAC_NAME_TASK);
    EXPECT(mt_send(g_c, &m, 3402, sizeof m.w), 0u);
    mac_exc_install();
    return t;
}

#define begin()                                                                                                        \
    begin_thread();                                                                                                    \
    CHECK(g_c != NULL)

static void end(struct rl_thread *t)
{
    mac_ipc_reset();
    rl_thread_bind(NULL);
    rl_thread_free(t);
    g_c = NULL;
}

/** @brief A handler on a fresh port with return codes a, b (then b again). */
static bool handler(exc_handler *h, int32_t a, int32_t b)
{
    memset(h, 0, sizeof *h);
    h->port = mt_port();
    h->ret[0] = a;
    h->ret[1] = h->ret[2] = h->ret[3] = b;
    h->new_pc = PC + 4;
    h->new_x0 = 0x5555;
    return h->port && exc_start(h);
}

static void brk_at(void)
{
    g_c->pc = PC;
    rl_common(g_c)->pend.kind = RL_PEND_NONE;
}

/** @brief The redirect a handled fault leaves. */
static uint64_t resumed(void)
{
    uint64_t pc = rl_common(g_c)->pend.kind == RL_PEND_REDIRECT ? rl_common(g_c)->pend.pc : 0;
    rl_common(g_c)->pend.kind = RL_PEND_NONE;
    return pc;
}

static uint32_t desc_disp(const exc_seen *s, unsigned i) { return s->w[9 + 3 * i] >> 16 & 0xff; }

TEST(breakpoint_goes_to_the_task_port_as_mach_exception_raise)
{
    struct rl_thread *t = begin();
    exc_handler h;
    CHECK(handler(&h, 0, 0));
    CHECK_EQ(exc_set(g_c, MAC_NAME_TASK, 3413, h.port, 0x1bfe, 0x80000001u, 6), 0);
    brk_at();
    CHECK_EQ(mac_brk(g_c, mac.vm.base, 1), RL_PENDING);
    CHECK_EQ(resumed(), PC);
    CHECK_EQ(atomic_load(&h.count), 1);
    const exc_seen *s = &h.seen[0];
    CHECK_EQ(s->w[0], 0x80001112u);
    CHECK_EQ(s->w[1], 84u);
    CHECK_EQ(s->w[3], h.port);
    CHECK_EQ(s->w[5], 2405u);
    CHECK_EQ(s->w[6], 2u);
    CHECK_EQ(s->w[7], MAC_NAME_THREAD);
    CHECK_EQ(desc_disp(s, 0), 17u);
    CHECK_EQ(s->w[10], MAC_NAME_TASK);
    CHECK_EQ(desc_disp(s, 1), 17u);
    CHECK_EQ(s->w[13], 0u);
    CHECK_EQ(s->w[14], 1u);
    CHECK_EQ(s->w[15], 6u);
    CHECK_EQ(s->w[16], 2u);
    CHECK_EQ((uint64_t)s->w[17] | (uint64_t)s->w[18] << 32, 1u);
    CHECK_EQ((uint64_t)s->w[19] | (uint64_t)s->w[20] << 32, PC);
    CHECK_EQ(mac_brk(g_c, mac.vm.base, 0x1234), RL_PENDING);
    CHECK_EQ(atomic_load(&h.count), 2);
    exc_stop(&h);
    end(t);
}

TEST(every_behavior_sends_its_upcall_and_a_state_reply_moves_the_pc)
{
    struct rl_thread *t = begin();
    static const struct {
        uint32_t behavior;
        uint32_t id, bits, size, ndesc;
        bool moves;
    } want[] = {
        { 1, 2401, 0x80001112u, 76, 2, false },          { 2, 2402, 0x1112u, 328, 0, true },
        { 0x80000002u, 2406, 0x1112u, 336, 0, true },     { 3, 2403, 0x80001112u, 356, 2, true },
        { 0x80000003u, 2407, 0x80001112u, 364, 2, true }, { 0x80000004u, 2408, 0x80001112u, 80, 1, false },
        { 0x80000005u, 2410, 0x80001112u, 360, 1, true },
    };
    for (unsigned i = 0; i < sizeof want / sizeof *want; i++) {
        exc_handler h;
        CHECK(handler(&h, 0, 0));
        CHECK_EQ(exc_set(g_c, MAC_NAME_TASK, 3413, h.port, 0x1bfe, want[i].behavior, 6), 0);
        brk_at();
        g_c->x[0] = 0x1111;
        CHECK_EQ(mac_brk(g_c, mac.vm.base, 1), RL_PENDING);
        CHECK_EQ(resumed(), want[i].moves ? PC + 4 : PC);
        CHECK_EQ(g_c->x[0], want[i].moves ? 0x5555u : 0x1111u);
        CHECK_EQ(atomic_load(&h.count), 1);
        const exc_seen *s = &h.seen[0];
        CHECK_EQ(s->w[0], want[i].bits);
        CHECK_EQ(s->w[1], want[i].size);
        CHECK_EQ(s->w[5], want[i].id);
        uint32_t off = want[i].ndesc ? 28 + 12 * want[i].ndesc : 24;
        if (want[i].ndesc)
            CHECK_EQ(s->w[6], want[i].ndesc);
        if (want[i].ndesc == 1) {
            uint32_t tok = s->w[7];
            CHECK(tok != MAC_NAME_TASK && tok != MAC_NAME_THREAD);
            CHECK_EQ(mt_type(tok), (uint32_t)MAC_TYPE_SEND);
        }
        off += 8;
        if (want[i].id == 2408 || want[i].id == 2410) {
            CHECK_EQ((uint64_t)s->w[off / 4] | (uint64_t)s->w[off / 4 + 1] << 32, 0x1000u + mh_pid());
            off += 8;
        }
        CHECK_EQ(s->w[off / 4], 6u);
        CHECK_EQ(s->w[off / 4 + 1], 2u);
        bool c64 = want[i].id >= 2405;
        if (c64) {
            CHECK_EQ(s->w[off / 4 + 2], 1u);
            CHECK_EQ((uint64_t)s->w[off / 4 + 4] | (uint64_t)s->w[off / 4 + 5] << 32, PC);
        } else {
            CHECK_EQ(s->w[off / 4 + 2], 1u);
            CHECK_EQ(s->w[off / 4 + 3], (uint32_t)PC);
        }
        off += 8 + (c64 ? 16 : 8);
        if (want[i].moves) {
            CHECK_EQ(s->w[off / 4], 6u);
            CHECK_EQ(s->w[off / 4 + 1], 68u);
            const uint32_t *st = &s->w[off / 4 + 2];
            CHECK_EQ((uint64_t)st[64] | (uint64_t)st[65] << 32, PC);
            CHECK_EQ(st[0], 0x1111u);
            CHECK_EQ(st[67], 1u);
        }
        CHECK_EQ(exc_set(g_c, MAC_NAME_TASK, 3413, 0, 0x1bfe, 1, 0), 0);
        exc_stop(&h);
    }
    end(t);
}

TEST(undefined_instruction_and_misaligned_access_raise_their_codes)
{
    struct rl_thread *t = begin();
    exc_handler h;
    CHECK(handler(&h, 0, 0));
    CHECK_EQ(exc_set(g_c, MAC_NAME_TASK, 3413, h.port, 0x1bfe, 0x80000002u, 6), 0);
    brk_at();
    CHECK_EQ(rl_undefined(g_c, mac.vm.base, PC, 7), RL_PENDING);
    CHECK_EQ(resumed(), PC + 4);
    const exc_seen *s = &h.seen[0];
    CHECK_EQ(s->w[5], 2406u);
    CHECK_EQ(s->w[8], 2u);
    CHECK_EQ(s->w[10], 1u);
    CHECK_EQ(s->w[12], 7u);
    g_c->x[1] = mt_scratch() + 1;
    CHECK_EQ(rl_align_fault(g_c, mac.vm.base, PC, 0xc85f7c20u), RL_PENDING);
    CHECK_EQ(resumed(), PC + 4);
    s = &h.seen[1];
    CHECK_EQ(s->w[8], 1u);
    CHECK_EQ(s->w[10], 0x101u);
    CHECK_EQ((uint64_t)s->w[12] | (uint64_t)s->w[13] << 32, mt_scratch() + 1);
    CHECK_EQ(atomic_load(&h.count), 2);
    exc_stop(&h);
    end(t);
}

TEST(the_thread_port_comes_first_and_a_failure_falls_to_the_task)
{
    struct rl_thread *t = begin();
    exc_handler th, tk;
    CHECK(handler(&th, 0, 5));
    CHECK(handler(&tk, 0, 0));
    CHECK_EQ(exc_set(g_c, MAC_NAME_THREAD, 3613, th.port, 0x1bfe, 0x80000002u, 6), 0);
    CHECK_EQ(exc_set(g_c, MAC_NAME_TASK, 3413, tk.port, 0x1bfe, 0x80000001u, 6), 0);
    brk_at();
    CHECK_EQ(mac_brk(g_c, mac.vm.base, 1), RL_PENDING);
    CHECK_EQ(resumed(), PC + 4);
    CHECK_EQ(atomic_load(&th.count), 1);
    CHECK_EQ(atomic_load(&tk.count), 0);
    brk_at();
    CHECK_EQ(mac_brk(g_c, mac.vm.base, 1), RL_PENDING);
    CHECK_EQ(resumed(), PC);
    CHECK_EQ(atomic_load(&th.count), 2);
    CHECK_EQ(atomic_load(&tk.count), 1);
    CHECK_EQ(tk.seen[0].w[5], 2405u);
    tk.ret[0] = tk.ret[1] = tk.ret[2] = tk.ret[3] = 5;
    brk_at();
    CHECK_EQ(mac_brk(g_c, mac.vm.base, 1), -1);
    CHECK_EQ(atomic_load(&th.count), 3);
    CHECK_EQ(atomic_load(&tk.count), 2);
    exc_stop(&th);
    exc_stop(&tk);
    end(t);
}

TEST(a_mask_without_the_type_a_dead_port_and_a_dropped_reply_go_on)
{
    struct rl_thread *t = begin();
    exc_handler h;
    CHECK(handler(&h, 0, 0));
    CHECK_EQ(exc_set(g_c, MAC_NAME_TASK, 3413, h.port, 0x4, 0x80000001u, 6), 0);
    brk_at();
    CHECK_EQ(mac_brk(g_c, mac.vm.base, 1), -1);
    CHECK_EQ(atomic_load(&h.count), 0);
    CHECK_EQ(exc_set(g_c, MAC_NAME_TASK, 3413, h.port, 0x40, 0x80000001u, 6), 0);
    uint32_t dead = mt_port();
    CHECK_EQ(exc_set(g_c, MAC_NAME_THREAD, 3613, dead, 0x40, 0x80000002u, 6), 0);
    CHECK_EQ(mac_ipc_destroy(dead), 0);
    brk_at();
    CHECK_EQ(mac_brk(g_c, mac.vm.base, 1), RL_PENDING);
    CHECK_EQ(atomic_load(&h.count), 1);
    CHECK_EQ(exc_set(g_c, MAC_NAME_THREAD, 3613, 0, 0x40, 1, 0), 0);
    h.drop = true;
    CHECK_EQ(exc_set(g_c, MAC_NAME_TASK, 3413, h.port, 0x40, 0x80000002u, 6), 0);
    brk_at();
    CHECK_EQ(mac_brk(g_c, mac.vm.base, 1), -1);
    CHECK_EQ(atomic_load(&h.count), 2);
    exc_stop(&h);
    end(t);
}

/** @brief Installs a SA_SIGINFO handler for sig through sigaction (46). */
static void catch_signal(int sig)
{
    uint64_t at = mt_scratch() + 0x6000;
    uint8_t sa[24] = { 0 };
    uint64_t h = CATCHER, tr = TRAMP;
    uint32_t flags = 0x40;
    memcpy(sa, &h, 8);
    memcpy(sa + 8, &tr, 8);
    memcpy(sa + 20, &flags, 4);
    memcpy(mac_host(at), sa, sizeof sa);
    uint64_t a[8] = { (uint64_t)sig, at, 0 };
    uint64_t r[2];
    EXPECT(mac_signal_call(g_c, 46, a, r), 0);
}

static void check_siginfo(int sig, int32_t code, uint64_t addr)
{
    CHECK_EQ(rl_common(g_c)->pend.pc, TRAMP);
    uint32_t si[8];
    memcpy(si, mac_host(g_c->x[3]), sizeof si);
    CHECK_EQ(g_c->x[2], (uint64_t)sig);
    CHECK_EQ(si[0], (uint32_t)sig);
    CHECK_EQ(si[2], (uint32_t)code);
    CHECK_EQ(si[3], 0u);
    CHECK_EQ((uint64_t)si[6] | (uint64_t)si[7] << 32, addr);
    rl_common(g_c)->pend.kind = RL_PEND_NONE;
}

TEST(unhandled_faults_become_the_macs_signals)
{
    struct rl_thread *t = begin();
    brk_at();
    CHECK_EQ(mac_brk(g_c, mac.vm.base, 1), -1);
    catch_signal(5);
    catch_signal(4);
    catch_signal(10);
    brk_at();
    CHECK_EQ(mac_brk(g_c, mac.vm.base, 1), RL_PENDING);
    check_siginfo(5, 0, PC);
    uint64_t mc = g_c->x[4] + 56;
    uint32_t esr;
    memcpy(&esr, mac_host(mc + 8), 4);
    CHECK_EQ(esr, 0xf2000001u);
    uint8_t uc[56];
    memcpy(uc, mac_host(g_c->x[4]), sizeof uc);
    uint64_t pc;
    memcpy(&pc, mac_host(mc + 16 + 32 * 8), 8);
    CHECK_EQ(pc, PC);
    g_c->sp = mt_scratch() + 4 * MAC_PAGE - 0x100;
    mac.signal_mask = 0;
    brk_at();
    CHECK_EQ(rl_undefined(g_c, mac.vm.base, PC, 7), RL_PENDING);
    check_siginfo(4, 2, PC);
    g_c->sp = mt_scratch() + 4 * MAC_PAGE - 0x100;
    mac.signal_mask = 0;
    g_c->x[1] = mt_scratch() + 1;
    brk_at();
    CHECK_EQ(rl_align_fault(g_c, mac.vm.base, PC, 0xc85f7c20u), RL_PENDING);
    check_siginfo(10, 1, mt_scratch() + 1);
    uint64_t fault_addr;
    memcpy(&fault_addr, mac_host(g_c->x[4] + 56), 8);
    CHECK_EQ(fault_addr, mt_scratch() + 1);
    g_c->sp = mt_scratch() + 4 * MAC_PAGE - 0x100;
    mac.signal_mask = 1u << 4;
    brk_at();
    CHECK_EQ(mac_brk(g_c, mac.vm.base, 1), -1);
    end(t);
}

RL_TEXT_BOUNDS_DECLARE();
RL_TEXT_BOUNDS_DEFINE()

#define F_LOAD UINT64_C(0x100002000)
#define F_STORE UINT64_C(0x100002100)
#define F_AFTER UINT64_C(0x100003000)
#define RO_PAGE UINT64_C(0x260000000)
#define NONE_PAGE UINT64_C(0x264000000)
#define HOLE UINT64_C(0x268000010)

static int g_after, g_tramp;
static uint32_t g_tramp_si[8];
static uint64_t g_tramp_far;
static uint32_t g_tramp_esr;

__attribute__((noinline)) RL_TEXT RL_LIFTED(lift_load);
__attribute__((noinline)) RL_TEXT RL_LIFTED(lift_store);
__attribute__((noinline)) RL_TEXT RL_LIFTED(lift_after);
__attribute__((noinline)) RL_TEXT RL_LIFTED(lift_tramp);

RL_LIFTED(lift_load)
{
    *(volatile uint64_t *)&c->x[0] = 0x77;
    uint64_t v;
    memcpy(&v, (const uint8_t *)(mem + c->x[1]), 8);
    c->x[0] = v;
    return c->x[30];
}

RL_LIFTED(lift_store)
{
    c->x[0] = 0x78;
    *(volatile uint64_t *)(void *)(mem + c->x[1]) = c->x[0];
    return c->x[30];
}

RL_LIFTED(lift_after)
{
    (void)mem;
    g_after++;
    c->x[0] = 0x99;
    return c->x[30];
}

RL_LIFTED(lift_tramp)
{
    g_tramp++;
    memcpy(g_tramp_si, mem + c->x[3], sizeof g_tramp_si);
    memcpy(&g_tramp_far, mem + c->x[4] + 56, 8);
    memcpy(&g_tramp_esr, mem + c->x[4] + 64, 4);
    return c->x[30];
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

/** @brief The lifted functions above registered, the fault handler installed, a read-only and a no-access page mapped
 * and the page at HOLE left unmapped. */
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
    if (rl_units_register(list, 1) != 0)
        return false;
    rl_dispatch_view(g_c);
    rl_fault_install(&mac.vm);
    if (rl_vm_set(&mac.vm, RO_PAGE, MAC_PAGE, RL_VM_R, 1, RL_VM_FRESH) != 0 ||
        rl_vm_set(&mac.vm, NONE_PAGE, MAC_PAGE, RL_VM_NONE, 1, RL_VM_FRESH) != 0)
        return false;
    g_after = g_tramp = 0;
    return true;
}

static int run_first(rl_ctx *c, uint64_t pc) { return rl_call_guest(c, mac.vm.base, pc); }

static int run_at(uint64_t fn, uint64_t addr)
{
    g_c->x[1] = addr;
    g_c->x[30] = 0;
    g_c->sp = mt_scratch() + 4 * MAC_PAGE - 0x100;
    rl_common(g_c)->pend.kind = RL_PEND_NONE;
    return mac_exc_run(g_c, fn, run_first);
}

TEST(a_load_of_unmapped_memory_in_lifted_code_is_exc_bad_access_invalid_address)
{
    struct rl_thread *t = begin();
    CHECK(lifted());
    exc_handler h;
    CHECK(handler(&h, 0, 0));
    h.new_pc = F_AFTER;
    CHECK_EQ(exc_set(g_c, MAC_NAME_TASK, 3413, h.port, 0x2, 0x80000002u, 6), 0);
    CHECK_EQ(run_at(F_LOAD, HOLE), RL_OK);
    CHECK_EQ(atomic_load(&h.count), 1);
    CHECK_EQ(g_after, 1);
    CHECK_EQ(g_c->x[0], 0x99u);
    const exc_seen *s = &h.seen[0];
    CHECK_EQ(s->w[5], 2406u);
    CHECK_EQ(s->w[1], 336u);
    CHECK_EQ(s->w[8], 1u);
    CHECK_EQ(s->w[9], 2u);
    CHECK_EQ((uint64_t)s->w[10] | (uint64_t)s->w[11] << 32, 1u);
    CHECK_EQ((uint64_t)s->w[12] | (uint64_t)s->w[13] << 32, (uint64_t)HOLE);
    CHECK_EQ(s->w[14], 6u);
    CHECK_EQ(s->w[15], 68u);
    const uint32_t *st = &s->w[16];
    CHECK_EQ((uint64_t)st[64] | (uint64_t)st[65] << 32, (uint64_t)F_LOAD);
    CHECK_EQ(st[0], 0x77u);
    exc_stop(&h);
    end(t);
}

TEST(a_store_to_read_only_memory_is_protection_failure_with_the_macs_syndrome)
{
    struct rl_thread *t = begin();
    CHECK(lifted());
    exc_handler h;
    CHECK(handler(&h, 0, 0));
    h.new_pc = F_AFTER;
    CHECK_EQ(exc_set(g_c, MAC_NAME_TASK, 3413, h.port, 0x2, 0x80000003u, 7), 0);
    CHECK_EQ(run_at(F_STORE, RO_PAGE + 16), RL_PENDING);
    CHECK_EQ(rl_common(g_c)->pend.kind, (uint32_t)RL_PEND_EXIT_PROCESS);
    rl_common(g_c)->pend.kind = RL_PEND_NONE;
    CHECK_EQ(atomic_load(&h.count), 1);
    CHECK_EQ(g_after, 0);
    const exc_seen *s = &h.seen[0];
    CHECK_EQ(s->w[5], 2407u);
    CHECK_EQ(s->w[1], 108u);
    CHECK_EQ(s->w[15], 1u);
    CHECK_EQ((uint64_t)s->w[17] | (uint64_t)s->w[18] << 32, 2u);
    CHECK_EQ((uint64_t)s->w[19] | (uint64_t)s->w[20] << 32, (uint64_t)RO_PAGE + 16);
    CHECK_EQ(s->w[21], 7u);
    CHECK_EQ(s->w[22], 4u);
    CHECK_EQ((uint64_t)s->w[23] | (uint64_t)s->w[24] << 32, (uint64_t)RO_PAGE + 16);
    CHECK_EQ(s->w[25], 0x92000047u);
    CHECK_EQ(s->w[26], 0u);
    CHECK_EQ(exc_set(g_c, MAC_NAME_TASK, 3413, h.port, 0x2, 0x80000001u, 6), 0);
    CHECK_EQ(run_at(F_LOAD, NONE_PAGE + 8), RL_PENDING);
    rl_common(g_c)->pend.kind = RL_PEND_NONE;
    s = &h.seen[1];
    CHECK_EQ(s->w[5], 2405u);
    CHECK_EQ((uint64_t)s->w[17] | (uint64_t)s->w[18] << 32, 2u);
    CHECK_EQ((uint64_t)s->w[19] | (uint64_t)s->w[20] << 32, (uint64_t)NONE_PAGE + 8);
    exc_stop(&h);
    end(t);
}

TEST(an_unanswered_memory_fault_is_sigsegv_or_sigbus_with_the_macs_codes)
{
    struct rl_thread *t = begin();
    CHECK(lifted());
    exc_handler h;
    CHECK(handler(&h, 5, 5));
    CHECK_EQ(exc_set(g_c, MAC_NAME_TASK, 3413, h.port, 0x2, 0x80000001u, 6), 0);
    catch_signal(11);
    catch_signal(10);
    mac.signal_mask = 0;
    CHECK_EQ(run_at(F_LOAD, HOLE), RL_OK);
    CHECK_EQ(atomic_load(&h.count), 1);
    CHECK_EQ(g_tramp, 1);
    CHECK_EQ(g_tramp_si[0], 11u);
    CHECK_EQ(g_tramp_si[2], 2u);
    CHECK_EQ((uint64_t)g_tramp_si[6] | (uint64_t)g_tramp_si[7] << 32, (uint64_t)HOLE);
    CHECK_EQ(g_tramp_far, (uint64_t)HOLE);
    CHECK_EQ(g_tramp_esr, 0x92000007u);
    mac_sigframe_clear();
    mac.signal_mask = 0;
    CHECK_EQ(run_at(F_STORE, RO_PAGE + 8), RL_OK);
    CHECK_EQ(g_tramp, 2);
    CHECK_EQ(g_tramp_si[0], 10u);
    CHECK_EQ(g_tramp_si[2], 1u);
    CHECK_EQ((uint64_t)g_tramp_si[6] | (uint64_t)g_tramp_si[7] << 32, (uint64_t)RO_PAGE + 8);
    CHECK_EQ(g_tramp_esr, 0x92000047u);
    mac_sigframe_clear();
    mac.signal_mask = 0;
    CHECK_EQ(run_at(F_LOAD, 8), RL_OK);
    CHECK_EQ(g_tramp, 3);
    CHECK_EQ(g_tramp_si[0], 11u);
    CHECK_EQ(g_tramp_esr, 0x92000006u);
    mac_sigframe_clear();
    mac.signal_mask = 0;
    exc_stop(&h);
    end(t);
}

TEST(exc_guard_goes_to_the_thread_port_then_the_task_port)
{
    struct rl_thread *t = begin();
    exc_handler th, tk;
    CHECK(handler(&th, 5, 5));
    CHECK(handler(&tk, 0, 0));
    CHECK_EQ(exc_set(g_c, MAC_NAME_THREAD, 3613, th.port, 0x1000, 0x80000001u, 6), 0);
    CHECK_EQ(exc_set(g_c, MAC_NAME_TASK, 3413, tk.port, 0x1000, 0x80000001u, 6), 0);
    mac_exc_guard(0x2000000100001f03ull, 0x1234);
    CHECK_EQ(atomic_load(&th.count), 1);
    CHECK_EQ(atomic_load(&tk.count), 1);
    const exc_seen *s = &tk.seen[0];
    CHECK_EQ(s->w[5], 2405u);
    CHECK_EQ(s->w[1], 84u);
    CHECK_EQ(s->w[15], 12u);
    CHECK_EQ((uint64_t)s->w[17] | (uint64_t)s->w[18] << 32, 0x2000000100001f03ull);
    CHECK_EQ((uint64_t)s->w[19] | (uint64_t)s->w[20] << 32, 0x1234u);
    exc_stop(&th);
    exc_stop(&tk);
    end(t);
}

#ifndef _WIN32
#include <errno.h>
#include <sys/wait.h>

/** @brief In a child with a handler for EXC_GUARD on its task port: act 0 destructs a port guarded with 0x1234 with the
 * wrong guard, act 1 unguards it with the wrong guard, act 2 sets the context of a strict guarded port, act 3 sends
 * through mach_msg2 without a control-flow option. The message's first 32 words come back in w (zero when none came),
 * the port's name in *name and the child's status in *st. */
static bool guard_child(int act, uint32_t w[32], uint32_t *name, int *st)
{
    int fd[2];
    if (pipe(fd) != 0)
        return false;
    pid_t p = fork();
    if (p == 0) {
        close(fd[0]);
        alarm(10);
        struct rl_thread *t = begin_thread();
        exc_handler h;
        if (!t || !handler(&h, 0, 0))
            _exit(2);
        h.out = fd[1];
        if (exc_set(g_c, MAC_NAME_TASK, 3413, h.port, 0x1000, 0x80000001u, 6) != 0)
            _exit(2);
        uint32_t n = mt_port();
        if (write(fd[1], &n, 4) != 4)
            _exit(3);
        if (mac_ipc_guard(n, 0x1234, act == 2 ? 1 : 0) != 0)
            _exit(4);
        if (act == 0)
            mac_ipc_destruct(n, 0, 0x9999);
        else if (act == 1)
            mac_ipc_unguard(n, 0x9999);
        else if (act == 2)
            mac_ipc_set_context(n, 7);
        else {
            uint64_t a[8] = { mt_scratch(), 1, 24ull << 32, 0, 0, 0, 0, 0 };
            mac_mach_msg2(g_c, a);
        }
        _exit(0);
    }
    close(fd[1]);
    memset(w, 0, 128);
    bool ok = read(fd[0], name, 4) == 4;
    ssize_t got = read(fd[0], w, 128);
    close(fd[0]);
    while (waitpid(p, st, 0) < 0 && errno == EINTR)
        ;
    return ok && (got == 128 || got == 0);
}

static uint64_t w64(const uint32_t *w, unsigned i) { return (uint64_t)w[i] | (uint64_t)w[i + 1] << 32; }

TEST(guard_violations_raise_exc_guard_with_the_macs_codes_then_kill)
{
    static const struct {
        int act;
        uint32_t flavor;
        uint64_t sub;
    } want[] = { { 0, 1, 0x1234 }, { 1, 0x10, 0x1234 }, { 2, 4, 0x1234 }, { 3, 3, 0 } };
    for (unsigned i = 0; i < sizeof want / sizeof *want; i++) {
        uint32_t w[32], name = 0;
        int st = 0;
        CHECK(guard_child(want[i].act, w, &name, &st));
        CHECK_EQ(st, SIGKILL);
        CHECK_EQ(w[5], 2405u);
        CHECK_EQ(w[15], 12u);
        uint64_t code = (UINT64_C(1) << 61) | (uint64_t)want[i].flavor << 32 | (want[i].act == 3 ? 0 : name);
        CHECK_EQ(w64(w, 17), code);
        CHECK_EQ(w64(w, 19), want[i].act == 3 ? UINT64_C(0x8000010000000001) : want[i].sub);
    }
}
#endif

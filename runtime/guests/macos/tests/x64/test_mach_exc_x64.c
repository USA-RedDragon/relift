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

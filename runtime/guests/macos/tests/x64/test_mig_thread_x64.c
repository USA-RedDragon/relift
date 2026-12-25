/**
 * @file test_mig_thread_x64.c
 * @brief thread_get_state and thread_set_state for an x86_64 process, as Rosetta answers them on the Mac (oracle
 * thread1.c and thread2.c built -arch x86_64 on Mac14,3, macOS 26.4.1): the x86 flavors and their counts, replies with
 * the request's bits, errors as mach_msg's own return code, the state of the calling thread and of a thread_create
 * thread, and TASK_BASIC_INFO_64 in its 10-word form.
 */
#include "../mig_test.h"
#include "x64.h"

static const rl_guest_desc x64_guest = {
    .name = "macos-x64-mig",
    .page_size = MAC_PAGE,
    .address_bits = MAC_VA_BITS,
    .tick_hz = 1000000000,
};

static uint64_t g_mem;

uint64_t mt_scratch(void) { return g_mem; }

static rl_ctx *g_c;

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
    if (rl_vm_set(&mac.vm, 0x250000000ull, 4 * MAC_PAGE, RL_VM_RW, 1, RL_VM_FRESH) != 0)
        return NULL;
    g_mem = 0x250000000ull;
    mac_ipc_reset();
    struct rl_thread *t = rl_thread_alloc();
    if (!t)
        return NULL;
    rl_thread_bind(t);
    g_c = t->ctx;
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

static uint64_t call(msg *m, int32_t id) { return mt_send(g_c, m, id, sizeof m->w); }

TEST(x86_64_thread_state_flavors_and_counts_are_rosettas)
{
    SPACE();
    rl_x64_regs r;
    rl_x64_regs_get(g_c, &r);
    for (unsigned i = 0; i < 16; i++)
        r.r[i] = 0x100 + i;
    r.rflags = 0x44;
    rl_x64_regs_set(g_c, &r);
    g_c->pc = 0x7ff81af04b4e;
    static const struct {
        int32_t flavor;
        uint32_t count;
        uint32_t kr;
    } want[] = { { 0, 0, 4 },   { 1, 0, 4 },   { 2, 0, 4 },   { 3, 0, 4 },   { 4, 42, 0 },  { 5, 131, 0 }, { 6, 4, 0 },
                 { 7, 44, 0 },  { 8, 133, 0 }, { 9, 6, 0 },   { 10, 0, 4 },  { 11, 16, 0 }, { 12, 18, 0 }, { 14, 0, 4 },
                 { 15, 0, 4 },  { 16, 0, 4 },  { 17, 211, 0 }, { 18, 213, 0 }, { 19, 0, 4 }, { 20, 0, 5 },  { 21, 0, 5 },
                 { 22, 0, 4 },  { 23, 0, 5 },  { 24, 0, 4 },  { 32, 0, 4 } };
    msg m;
    for (unsigned i = 0; i < sizeof want / sizeof *want; i++) {
        REQ(&m, MAC_NAME_THREAD, (uint32_t)want[i].flavor, 1296);
        CHECK_EQ(call(&m, 3603), want[i].kr);
        if (!want[i].kr) {
            CHECK_EQ(mt_simple(&m, 3603, 0x1500u), 0);
            CHECK_EQ(W(&m, 36), want[i].count);
        }
    }
    REQ(&m, MAC_NAME_THREAD, 4, 42);
    CHECK_EQ(call(&m, 3603), 0u);
    CHECK_EQ(W64(&m, 40), 0x100u);
    CHECK_EQ(W64(&m, 48), 0x103u);
    CHECK_EQ(W64(&m, 56), 0x101u);
    CHECK_EQ(W64(&m, 64), 0x102u);
    CHECK_EQ(W64(&m, 72), 0x107u);
    CHECK_EQ(W64(&m, 96), 0x104u);
    CHECK_EQ(W64(&m, 40 + 8 * 15), 0x10fu);
    CHECK_EQ(W64(&m, 40 + 8 * 16), 0x7ff81af04b4eu);
    CHECK_EQ(W64(&m, 40 + 8 * 17), 0x246u);
    CHECK_EQ(W64(&m, 40 + 8 * 18), 0x2bu);
    REQ(&m, MAC_NAME_THREAD, 6, 4);
    CHECK_EQ(call(&m, 3603), 0u);
    CHECK_EQ(W(&m, 40), 0xdeu);
    REQ(&m, MAC_NAME_THREAD, 9, 6);
    CHECK_EQ(call(&m, 3603), 0u);
    uint32_t ex[6] = { 6, 4, 0xde, 0, 0, 0 };
    CHECK_EQ(memcmp(&m.w[10], ex, sizeof ex), 0);
    REQ(&m, MAC_NAME_THREAD, 5, 131);
    CHECK_EQ(call(&m, 3603), 0u);
    CHECK_EQ(W(&m, 48) & 0xffffu, (uint32_t)g_c->fcw);
    CHECK_EQ(W(&m, 72), g_c->mxcsr);
    CHECK_EQ(W(&m, 76), 0xffffu);
    static const uint32_t short_cnt[][2] = { { 4, 41 }, { 5, 130 }, { 6, 3 }, { 7, 43 }, { 17, 210 } };
    for (unsigned i = 0; i < 5; i++) {
        REQ(&m, MAC_NAME_THREAD, short_cnt[i][0], short_cnt[i][1]);
        CHECK_EQ(call(&m, 3603), 4u);
    }
    done(t);
}

TEST(x86_64_thread_set_state_takes_its_own_flavors)
{
    SPACE();
    msg m;
    REQ(&m, MAC_NAME_THREAD, 5, 131);
    CHECK_EQ(call(&m, 3603), 0u);
    uint32_t fs[2 + 131] = { 5, 131 };
    memcpy(fs + 2, &m.w[10], 4 * 131);
    fs[2 + 2 + 40 + 0] = 0x77;
    mt_body(&m, MAC_NAME_THREAD, fs, 133);
    CHECK_EQ(call(&m, 3604), 0u);
    CHECK_EQ(mt_simple(&m, 3604, 0x1500u), 0);
    uint32_t x0 = 0;
    memcpy(&x0, &g_c->xmm[0], 4);
    CHECK_EQ(x0, 0x77u);
    uint32_t es[2 + 4] = { 6, 4, 0xde, 0, 0, 0 };
    mt_body(&m, MAC_NAME_THREAD, es, 6);
    CHECK_EQ(call(&m, 3604), 0u);
    CHECK_EQ(mt_simple(&m, 3604, 0x1500u), 4);
    uint32_t arm[2 + 68] = { 6, 68 };
    mt_body(&m, MAC_NAME_THREAD, arm, 70);
    CHECK_EQ(call(&m, 3604), 0u);
    CHECK_EQ(mt_simple(&m, 3604, 0x1500u), 4);
    g_c->pc = 0x10000;
    REQ(&m, MAC_NAME_THREAD, 4, 42);
    CHECK_EQ(call(&m, 3603), 0u);
    uint32_t ts[2 + 42] = { 4, 42 };
    memcpy(ts + 2, &m.w[10], 4 * 42);
    ts[2] = 0x55;
    ts[2 + 32] = 0x20000;
    mt_body(&m, MAC_NAME_THREAD, ts, 44);
    CHECK_EQ(call(&m, 3604), 0u);
    CHECK_EQ(mt_simple(&m, 3604, 0x1500u), 0);
    CHECK_EQ(g_c->r[RL_X64_RAX], 0x55u);
    CHECK_EQ(mac_signal_check(g_c, g_c->pc), RL_PENDING);
    CHECK_EQ(rl_common(g_c)->pend.pc, 0x20000u);
    rl_common(g_c)->pend.kind = RL_PEND_NONE;
    done(t);
}

TEST(x86_64_thread_create_state_starts_cleared)
{
    SPACE();
    msg m;
    EMPTY(&m, MAC_NAME_TASK);
    CHECK_EQ(call(&m, 3411), 0u);
    uint32_t th = W(&m, 28);
    REQ(&m, th, 4, 42);
    CHECK_EQ(call(&m, 3603), 0u);
    for (unsigned i = 0; i < 34; i++)
        CHECK_EQ(m.w[10 + i], 0u);
    CHECK_EQ(W64(&m, 40 + 8 * 17), 0x203u);
    CHECK_EQ(W64(&m, 40 + 8 * 18), 0x2bu);
    REQ(&m, th, 6, 4);
    CHECK_EQ(call(&m, 3603), 0u);
    CHECK_EQ(W(&m, 40), 0xdeu);
    REQ(&m, MAC_NAME_TASK, 6, 0);
    CHECK_EQ(call(&m, 3412), 4u);
    done(t);
}

TEST(x86_64_task_basic_info_64_has_its_ten_word_form)
{
    SPACE();
    msg m;
    REQ(&m, MAC_NAME_TASK, 5, 9);
    CHECK_EQ(call(&m, 3405), 0u);
    CHECK_EQ(mt_simple(&m, 3405, 0x1200u), 4);
    REQ(&m, MAC_NAME_TASK, 5, 10);
    CHECK_EQ(call(&m, 3405), 0u);
    CHECK_EQ(mt_simple(&m, 3405, 0x1200u), 0);
    CHECK_EQ(W(&m, 36), 10u);
    CHECK_EQ(W(&m, 76), 1u);
    done(t);
}

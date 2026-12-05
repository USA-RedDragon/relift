/**
 * @file test_run.c
 * @brief The GameCube run layer with hand-written lifted code shaped like
 * the emitter's: the CPU's accesses outside MEM1's cached window in memory
 * order (MEM1's uncached window, the EXI registers), a UART write through
 * them, and the halt of a branch to itself ending rl_call_guest.
 */
#include "gcmain.h"
#include "ppc.h"
#include "runner.h"

#include <string.h>

static uint8_t g_space[0x100];

/* Memory order, first byte low, of a big-endian register value of n bytes. */
static uint64_t be(uint64_t v, unsigned n)
{
    uint64_t r = 0;
    for (unsigned i = 0; i < n; i++)
        r |= (v >> (8 * (n - 1 - i)) & 0xFFu) << (8 * i);
    return r;
}

static void exi_write(rl_ctx *c, uint8_t *mem, uint32_t reg, uint32_t v) { rl_gc_cpu_write(c, mem, 0xCC006800u + reg, 4, be(v, 4)); }

/* 0x80003100: selects the IPL chip, writes "ok\r" to its UART through
 * immediate transfers polled like libogc's, then `b .`. */
static uint64_t prog(rl_ctx *c, uint8_t *mem)
{
    static const uint32_t words[][2] = {{0xA0010000u, 4}, {0x6F6B0D00u, 3}};
    exi_write(c, mem, 0x0, 1u << 8 | 3u << 4);
    for (unsigned i = 0; i < 2; i++) {
        exi_write(c, mem, 0x10, words[i][0]);
        exi_write(c, mem, 0xC, (words[i][1] - 1) << 4 | 1u << 2 | 1u);
        while (rl_gc_cpu_read(c, mem, 0xCC00680Cu, 4) & be(1, 4))
            ;
    }
    exi_write(c, mem, 0x0, 0);
    if (rl_gc_halt(c, mem) != RL_OK)
        return RL_PENDING;
    return 0x80003100u;
}

/* 0x80003200: returns to LR. */
static uint64_t leaf(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    c->r[3] += 1;
    return c->lr;
}

static const rl_fn_entry fns[] = {{0x80003100u, 4, 0, prog}, {0x80003200u, 8, 0, leaf}};

TEST(gc_run_accesses_outside_the_cached_window_reach_the_machine_in_memory_order)
{
    rl_gc *m = rl_gc_create();
    rl_gc_run_attach(m);
    uint8_t *mem1 = rl_gc_mem1(m);
    rl_ctx c;
    memset(&c, 0, sizeof c);
    rl_gc_cpu_write(&c, g_space, 0xC0001000u, 4, be(0x11223344u, 4));
    CHECK(mem1[0x1000] == 0x11 && mem1[0x1003] == 0x44);
    CHECK_EQ(rl_gc_cpu_read(&c, g_space, 0xC0001001u, 2), be(0x2233u, 2));
    rl_gc_cpu_write(&c, g_space, 0xCC006810u, 4, be(0xCAFEF00Du, 4));
    CHECK_EQ(rl_gc_cpu_read(&c, g_space, 0xCC006810u, 4), be(0xCAFEF00Du, 4));
    CHECK_EQ(rl_gc_unmapped(m), 0);
    rl_gc_destroy(m);
}

TEST(gc_run_a_uart_program_halts_and_ends_the_call)
{
    static const rl_guest_desc guest = {.name = "gc-test", .page_size = 0x1000, .address_bits = 32, .tick_hz = RL_GC_CPU_HZ};
    CHECK_EQ(rl_core_init(&guest, rl_ppc_cpu()), 0);
    rl_units_reset();
    static rl_unit u;
    memset(&u, 0, sizeof u);
    u.abi_version = RL_ABI_VERSION;
    u.ctx_size = sizeof(rl_ctx);
    u.fn_count = 2;
    u.fns = fns;
    u.name = "gc-test";
    const rl_unit *list[] = {&u};
    CHECK_EQ(rl_units_register(list, 1), 0);
    struct rl_thread *t = rl_thread_alloc();
    CHECK(t != NULL);
    rl_thread_bind(t);
    rl_gc *m = rl_gc_create();
    rl_gc_run_attach(m);
    rl_ctx *c = t->ctx;
    CHECK_EQ(rl_call_guest(c, g_space, 0x80003100u), RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
    CHECK_EQ(c->pend.code, 0);
    size_t n;
    const uint8_t *b = rl_gc_uart_bytes(m, &n);
    CHECK_EQ(n, 3);
    CHECK(memcmp(b, "ok\r", 3) == 0);
    rl_gc_destroy(m);
}
TEST(gc_run_icbi_unbinds_code_and_rebinds_it_only_over_the_same_bytes)
{
    static const rl_guest_desc guest = {.name = "gc-test", .page_size = 0x1000, .address_bits = 32, .tick_hz = RL_GC_CPU_HZ};
    CHECK_EQ(rl_core_init(&guest, rl_ppc_cpu()), 0);
    rl_units_reset();
    static rl_unit u;
    memset(&u, 0, sizeof u);
    u.abi_version = RL_ABI_VERSION;
    u.ctx_size = sizeof(rl_ctx);
    u.fn_count = 2;
    u.fns = fns;
    u.name = "gc-test";
    const rl_unit *list[] = {&u};
    CHECK_EQ(rl_units_register(list, 1), 0);
    struct rl_thread *t = rl_thread_alloc();
    rl_thread_bind(t);
    rl_gc *m = rl_gc_create();
    uint8_t *mem1 = rl_gc_mem1(m);
    mem1[0x3200] = 0x38; /* the bytes the function was lifted from */
    rl_gc_run_attach(m);
    CHECK_EQ(rl_gc_code_init(list, 1, NULL, 0), 0);
    rl_ctx *c = t->ctx;
    CHECK(rl_dispatch_find(0x80003200u) == leaf);
    /* icbi of a line in the function's extent unbinds it ... */
    rl_ppc_sup(c, g_space, RL_PPC_SUP_ICBI, 0x80003204u, 1);
    CHECK(rl_dispatch_find(0x80003200u) == NULL);
    CHECK(rl_dispatch_find(0x80003100u) == prog);
    /* ... and the next entry binds it again over the same bytes. */
    c->lr = 0x9000;
    c->r[3] = 0;
    CHECK_EQ(rl_call_guest(c, g_space, 0x80003200u), RL_OK);
    CHECK_EQ(c->r[3], 1);
    CHECK(rl_dispatch_find(0x80003200u) == leaf);
    /* Changed bytes are never run as the old lifted code. */
    mem1[0x3203] = 0xFF;
    rl_ppc_sup(c, g_space, RL_PPC_SUP_ICFI, 0, 1);
    CHECK(rl_dispatch_find(0x80003200u) == NULL);
    CHECK(rl_dispatch_find(0x80003100u) == NULL);
    c->r[3] = 0;
    CHECK(rl_call_guest(c, g_space, 0x80003200u) != RL_OK);
    CHECK_EQ(c->r[3], 0);
    rl_gc_destroy(m);
}

/* 0x00000C00 (physical, as the vectors run): adds 2 to r3, returns to LR. */
static uint64_t vec(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    c->r[3] += 2;
    return c->lr;
}

static const rl_fn_entry vec_fns[] = {{0x00000C00u, 8, 0, vec}};

TEST(gc_run_traced_code_runs_only_over_the_bytes_it_was_lifted_from)
{
    static const rl_guest_desc guest = {.name = "gc-test", .page_size = 0x1000, .address_bits = 32, .tick_hz = RL_GC_CPU_HZ};
    CHECK_EQ(rl_core_init(&guest, rl_ppc_cpu()), 0);
    rl_units_reset();
    static rl_unit u;
    memset(&u, 0, sizeof u);
    u.abi_version = RL_ABI_VERSION;
    u.ctx_size = sizeof(rl_ctx);
    u.fn_count = 1;
    u.fns = vec_fns;
    u.name = "gc-test-traced";
    const rl_unit *list[] = {&u};
    CHECK_EQ(rl_units_register(list, 1), 0);
    struct rl_thread *t = rl_thread_alloc();
    rl_thread_bind(t);
    rl_gc *m = rl_gc_create();
    uint8_t *mem1 = rl_gc_mem1(m);
    /* The bytes the boot trace found at 0xC00: li r11,12 at +4. */
    static const uint8_t bytes[] = {0x7D, 0x70, 0x43, 0xA6, 0x39, 0x60, 0x00, 0x0C};
    const rl_gc_code_region traced[] = {{0x00000C00u, sizeof bytes, bytes}};
    rl_gc_run_attach(m);
    CHECK_EQ(rl_gc_code_init(list, 1, traced, 1), 0);
    rl_ctx *c = t->ctx;
    /* Before the program writes the vector, the function is unbound and an
     * entry stops as missed code. */
    CHECK(rl_dispatch_find(0x00000C00u) == NULL);
    c->lr = 0x9000;
    c->r[3] = 0;
    CHECK(rl_call_guest(c, g_space, 0x00000C00u) != RL_OK);
    CHECK_EQ(c->r[3], 0);
    /* Once the bytes are there (written through the cached window), it runs,
     * and stays unbound: each entry checks the bytes again. */
    memcpy(mem1 + 0xC00, bytes, sizeof bytes);
    CHECK_EQ(rl_call_guest(c, g_space, 0x00000C00u), RL_OK);
    CHECK_EQ(c->r[3], 2);
    CHECK(rl_dispatch_find(0x00000C00u) == NULL);
    /* A write that changes them, with no icbi, never runs the old code. */
    mem1[0xC07] = 0x0D;
    c->r[3] = 0;
    CHECK(rl_call_guest(c, g_space, 0x00000C00u) != RL_OK);
    CHECK_EQ(c->r[3], 0);
    /* The physical window is MEM1. */
    CHECK_EQ(rl_gc_mem1_offset(0x00000C00u, 4), 0xC00);
    CHECK_EQ(rl_gc_mem1_offset(RL_GC_MEM1_SIZE - 2, 4), -1);
    rl_gc_destroy(m);
}

TEST(gc_run_a_physical_address_runs_the_lifted_code_of_its_cached_alias)
{
    static const rl_guest_desc guest = {.name = "gc-test", .page_size = 0x1000, .address_bits = 32, .tick_hz = RL_GC_CPU_HZ};
    CHECK_EQ(rl_core_init(&guest, rl_ppc_cpu()), 0);
    rl_units_reset();
    static rl_unit u;
    memset(&u, 0, sizeof u);
    u.abi_version = RL_ABI_VERSION;
    u.ctx_size = sizeof(rl_ctx);
    u.fn_count = 2;
    u.fns = fns;
    u.name = "gc-test-alias";
    const rl_unit *list[] = {&u};
    CHECK_EQ(rl_units_register(list, 1), 0);
    struct rl_thread *t = rl_thread_alloc();
    rl_thread_bind(t);
    rl_gc *m = rl_gc_create();
    rl_gc_run_attach(m);
    CHECK_EQ(rl_gc_code_init(list, 1, NULL, 0), 0);
    rl_ctx *c = t->ctx;
    c->lr = 0x9000;
    c->r[3] = 5;
    /* 0x3200 with translation off is 0x80003200's bytes. */
    CHECK_EQ(rl_call_guest(c, g_space, 0x00003200u), RL_OK);
    CHECK_EQ(c->r[3], 6);
    CHECK_EQ(rl_gc_run_get_stats()->physical, 1);
    /* Outside MEM1 there is no alias. */
    CHECK(rl_call_guest(c, g_space, 0x01900000u) != RL_OK);
    rl_gc_destroy(m);
}

TEST(gc_run_the_decrementer_and_time_base_count_at_the_bus_clock_over_four)
{
    rl_gc *m = rl_gc_create();
    rl_gc_run_attach(m);
    rl_ctx c;
    memset(&c, 0, sizeof c);
    rl_ppc_sup(&c, g_space, RL_PPC_SUP_TBU_WRITE, 0x12, 1);
    rl_ppc_sup(&c, g_space, RL_PPC_SUP_TBL_WRITE, 0, 1);
    uint64_t tb = rl_ppc_timebase(&c);
    CHECK(tb >> 32 == 0x12);
    CHECK((uint32_t)tb < 40500000u); /* under a second since the write */
    rl_ppc_sup(&c, g_space, RL_PPC_SUP_DEC_WRITE, 0x7FFFFFFF, 1);
    uint32_t d = (uint32_t)rl_ppc_sup(&c, g_space, RL_PPC_SUP_DEC_READ, 0, 1);
    CHECK(d <= 0x7FFFFFFFu && d > 0x7FFFFFFFu - 40500000u);
    CHECK_EQ(rl_ppc_sup(&c, g_space, RL_PPC_SUP_WPAR_READ, 0x0C008001u, 1), 0x0C008000u);
    CHECK_EQ(rl_ppc_sup(&c, g_space, RL_PPC_SUP_DEC_READ, 0, 0), 0);
    rl_gc_destroy(m);
}
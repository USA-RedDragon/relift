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

static const rl_fn_entry fns[] = {{0x80003100u, 4, 0, prog}};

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
    u.fn_count = 1;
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

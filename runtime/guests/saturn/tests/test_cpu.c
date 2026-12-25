/**
 * @file test_cpu.c
 * @brief The Saturn machine with SH layer threads on both CPUs and
 * hand-written entry blocks standing in for lifted code: SCU interrupts
 * reaching the master with their vectors in priority order and against the
 * mask, the slave's blanking interrupts, the HLE boot state, the HLE BIOS
 * functions, and both SH-2s running in order on shared work RAM after SSHON,
 * parked by SSHOFF and restarted by a second SSHON.
 */
#include "satt.h"

static struct {
    uint32_t taken[16];
    int n;
} seen;

static uint64_t entry(rl_ctx *c, uint32_t vector)
{
    rl_saturn *m = ((sat_cpu *)c->ints->opaque)->m;
    seen.taken[seen.n++ & 15] = vector;
    c->r15 -= 4u;
    rl_saturn_store(m, c->r15, 4, rl_sh_sr(c));
    c->r15 -= 4u;
    rl_saturn_store(m, c->r15, 4, c->ret);
    c->imask = c->level;
    c->time.budget -= 13;
    uint32_t sr = rl_saturn_load(m, c->r15 + 4u, 4);
    c->r15 += 8u;
    rl_sh_set_sr(c, sr);
    return RL_OK;
}

#define IRQ(v)                                                                                                         \
    static uint64_t irq_##v(rl_ctx *c, uint8_t *mem) { return (void)mem, entry(c, v); }
IRQ(0x40)
IRQ(0x41)
IRQ(0x43)
IRQ(0x47)

static int routine_calls;

static uint64_t routine(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    routine_calls++;
    c->r0 = 0xDEAD;
    c->r4 = 0xBEEF;
    return RL_OK;
}

static const rl_fn_entry fns[] = {
    {RL_SH_ENTRY_INTERRUPT(0x40), 1, 0, irq_0x40},
    {RL_SH_ENTRY_INTERRUPT(0x41), 1, 0, irq_0x41},
    {RL_SH_ENTRY_INTERRUPT(0x43), 1, 0, irq_0x43},
    {RL_SH_ENTRY_INTERRUPT(0x47), 1, 0, irq_0x47},
    {0x06004200u, 2, 0, routine},
};

static satt *boot_cpus(void)
{
    memset(&seen, 0, sizeof seen);
    satt *t = satt_new(NULL, true, fns, (uint32_t)(sizeof fns / sizeof fns[0]));
    if (!t)
        return NULL;
    rl_ctx *c = t->t[0]->ctx;
    c->r15 = 0x06008000u;
    c->imask = 0;
    rl_sched_run(t->k[0]);
    return t;
}

TEST(saturn_scu_interrupts_reach_the_master_by_priority_with_their_vectors)
{
    satt *t = boot_cpus();
    CHECK(t != NULL);
    rl_ctx *c = t->t[0]->ctx;
    satt_w(t, 0xFFFFFEE0u, 2, 1);
    satt_w(t, 0x25FE00A0u, 4, 0xBF76u);
    sat_scu_raise(t->m, SCU_TIMER0, satt_now(t));
    sat_scu_raise(t->m, SCU_VBLANK_IN, satt_now(t));
    sat_scu_raise(t->m, SCU_SMPC, satt_now(t));
    CHECK_EQ(c->irq_level, 15);
    CHECK_EQ(rl_sync(c, t->mem, 0x06004000u), RL_OK);
    CHECK_EQ(seen.n, 3);
    CHECK_EQ(seen.taken[0], 0x40u);
    CHECK_EQ(seen.taken[1], 0x43u);
    CHECK_EQ(seen.taken[2], 0x47u);
    CHECK_EQ(t->m->scu.ist & 0x89u, 0);
    CHECK_EQ(c->irq_level, 0);
    CHECK_EQ(c->r15, 0x06008000u);
    CHECK_EQ(c->imask, 0);
    satt_free(t);
}

TEST(saturn_the_master_mask_holds_back_scu_levels)
{
    satt *t = boot_cpus();
    CHECK(t != NULL);
    rl_ctx *c = t->t[0]->ctx;
    satt_w(t, 0xFFFFFEE0u, 2, 1);
    satt_w(t, 0x25FE00A0u, 4, 0xBF76u);
    c->imask = 0xC;
    sat_scu_raise(t->m, SCU_TIMER0, satt_now(t));
    CHECK_EQ(rl_sync(c, t->mem, 0x06004000u), RL_OK);
    CHECK_EQ(seen.n, 0);
    CHECK_EQ(t->m->scu.ist & 8u, 8u);
    sat_scu_raise(t->m, SCU_VBLANK_IN, satt_now(t));
    CHECK_EQ(rl_sync(c, t->mem, 0x06004000u), RL_OK);
    CHECK_EQ(seen.n, 1);
    CHECK_EQ(seen.taken[0], 0x40u);
    c->imask = 0xB;
    CHECK_EQ(rl_sync(c, t->mem, 0x06004000u), RL_OK);
    CHECK_EQ(seen.n, 2);
    CHECK_EQ(seen.taken[1], 0x43u);
    satt_free(t);
}

TEST(saturn_the_slave_takes_blanking_interrupts_once_on)
{
    satt *t = boot_cpus();
    CHECK(t != NULL);
    rl_ctx *s = t->t[1]->ctx;
    s->r15 = 0x06007000u;
    s->imask = 0;
    sat_slave_irl(t->m, 1, 0);
    CHECK_EQ(s->irq_level, 0);
    t->m->slave_on = true;
    sat_slave_irl(t->m, 3, 0);
    CHECK_EQ(s->irq_level, 6);
    CHECK_EQ(rl_sh_deliverable(s), 6u);
    CHECK_EQ(rl_sh7604_ack(&t->m->sh[1], 6), 0x43u);
    t->m->sc[1].ints.ack(t->m->sc[1].ints.opaque, 6);
    CHECK_EQ(t->m->slave_irl, 2u);
    CHECK_EQ(s->irq_level, 2);
    satt_free(t);
}

static uint8_t ip[0x1000];
static const uint8_t first_read[16] = {0x00, 0x09, 0x00, 0x09, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static rl_saturn_image image(void)
{
    memset(ip, 0, sizeof ip);
    memcpy(ip, "SEGA SEGASATURN ", 16);
    put32(ip + 0xE0, 0x1000);
    put32(ip + 0xE8, 0x06003000u);
    put32(ip + 0xEC, 0x06002800u);
    put32(ip + 0xF0, 0x06004000u);
    put32(ip + 0xF4, sizeof first_read);
    ip[0xE00] = 0xA0;
    ip[0xFFF] = 0x5A;
    return (rl_saturn_image){.ip = ip, .ip_size = sizeof ip, .first_read = first_read, .first_read_size = sizeof first_read};
}

TEST(saturn_hle_boot_leaves_the_bios_state)
{
    satt *t = boot_cpus();
    CHECK(t != NULL);
    rl_saturn_image img = image();
    uint32_t pc = rl_saturn_boot(t->m, &img);
    CHECK_EQ(pc, 0x06002E00u);
    rl_ctx *c = t->t[0]->ctx;
    CHECK_EQ(c->vbr, 0x06000000u);
    CHECK_EQ(c->r15, 0x06003000u);
    CHECK_EQ(c->imask, 15);
    CHECK_EQ(t->m->stack_slave, 0x06002800u);
    CHECK_EQ(rl_saturn_load(t->m, 0x06002E00u, 1), 0xA0u);
    CHECK_EQ(rl_saturn_load(t->m, 0x06002FFFu, 1), 0x5Au);
    CHECK_EQ(rl_saturn_load(t->m, 0x06002000u, 4), 0x53454741u);
    CHECK_EQ(rl_saturn_load(t->m, 0x06004000u, 4), 0x00090009u);
    CHECK_EQ(rl_saturn_load(t->m, 0x0600400Cu, 4), 0x090A0B0Cu);
    CHECK_EQ(rl_saturn_load(t->m, 0x06000310u, 4), RL_SATURN_BIOS_STUBS + 8u);
    CHECK_EQ(rl_saturn_load(t->m, 0x06000100u, 4), RL_SATURN_BIOS_STUBS + 4u * 32u);
    CHECK_EQ(rl_saturn_load(t->m, 0x0600010Cu, 4), RL_SATURN_BIOS_STUBS + 4u * 35u);
    CHECK_EQ(rl_saturn_load(t->m, 0x06000400u + 0x40u * 4u, 4), RL_SATURN_BIOS_STUBS + 4u * 12u);
    CHECK_EQ(rl_saturn_load(t->m, 0x06000348u, 4), 0xBFFFu);
    CHECK_EQ(satt_r(t, 0xFFFFFEE0u, 2) & 1u, 1u);
    CHECK_EQ(satt_r(t, 0xFFFFFE60u, 2), 0x0F00u);
    CHECK_EQ(rl_saturn_read(t->m, RL_SATURN_SLAVE, 0xFFFFFEE0u, 2) & 1u, 0);
    rl_ctx *s = t->t[1]->ctx;
    rl_saturn_store(t->m, 0x06000250u, 4, 0x06004000u);
    CHECK_EQ(rl_saturn_slave_entry(t->m, s), 0x06004000u);
    CHECK_EQ(s->vbr, 0x06000400u);
    CHECK_EQ(s->r15, 0x06002800u);
    img.ip_size = 8;
    CHECK_EQ(rl_saturn_boot(t->m, &img), 0);
    img = image();
    put32(ip + 0xF0, 0x05000000u);
    CHECK_EQ(rl_saturn_boot(t->m, &img), 0);
    satt_free(t);
}

static uint64_t call_bios(satt *t, rl_ctx *c, uint32_t table)
{
    uint32_t a = rl_saturn_load(t->m, table, 4);
    rl_fn f = rl_dispatch_find_ctx(c, a);
    if (!f)
        return 0xFFFF;
    return f(c, t->mem);
}

TEST(saturn_hle_bios_interrupt_and_mask_services)
{
    satt *t = boot_cpus();
    CHECK(t != NULL);
    rl_saturn_image img = image();
    CHECK(rl_saturn_boot(t->m, &img) != 0);
    rl_ctx *c = t->t[0]->ctx;
    c->r4 = 0x94;
    c->r5 = 0x06004100u;
    CHECK_EQ(call_bios(t, c, 0x06000310u), RL_OK);
    CHECK_EQ(rl_saturn_load(t->m, 0x06000250u, 4), 0x06004100u);
    c->r4 = 0x94;
    CHECK_EQ(call_bios(t, c, 0x06000314u), RL_OK);
    CHECK_EQ(c->r0, 0x06004100u);
    c->r4 = 0x94;
    c->r5 = 0;
    CHECK_EQ(call_bios(t, c, 0x06000310u), RL_OK);
    CHECK_EQ(rl_saturn_load(t->m, 0x06000250u, 4), RL_SATURN_BIOS_STUBS + 4u * 12u);
    c->r4 = 0xBFF6u;
    CHECK_EQ(call_bios(t, c, 0x06000340u), RL_OK);
    CHECK_EQ(t->m->scu.ims, 0xBFF6u);
    CHECK_EQ(rl_saturn_load(t->m, 0x06000348u, 4), 0xBFF6u);
    c->r4 = ~0x8u;
    c->r5 = 0x1u;
    CHECK_EQ(call_bios(t, c, 0x06000344u), RL_OK);
    CHECK_EQ(t->m->scu.ims, 0xBFF7u & ~0x8u);
    c->r4 = 7;
    CHECK_EQ(call_bios(t, c, 0x06000330u), RL_OK);
    CHECK_EQ(c->r0, 1u);
    CHECK_EQ(call_bios(t, c, 0x06000330u), RL_OK);
    CHECK_EQ(c->r0, 0);
    CHECK_EQ(call_bios(t, c, 0x06000334u), RL_OK);
    CHECK_EQ(call_bios(t, c, 0x06000330u), RL_OK);
    CHECK_EQ(c->r0, 1u);
    satt_free(t);
}

TEST(saturn_hle_bios_scu_routine_runs_from_the_vector_stub)
{
    satt *t = boot_cpus();
    CHECK(t != NULL);
    rl_saturn_image img = image();
    CHECK(rl_saturn_boot(t->m, &img) != 0);
    rl_ctx *c = t->t[0]->ctx;
    c->r4 = 0x43;
    c->r5 = 0x06004200u;
    CHECK_EQ(call_bios(t, c, 0x06000300u), RL_OK);
    c->r4 = 0x43;
    CHECK_EQ(call_bios(t, c, 0x06000304u), RL_OK);
    CHECK_EQ(c->r0, 0x06004200u);
    c->r15 = 0x06003000u;
    rl_sh_set_sr(c, 0x00u);
    c->r15 -= 4u;
    rl_saturn_store(t->m, c->r15, 4, 0x00000001u);
    c->r15 -= 4u;
    rl_saturn_store(t->m, c->r15, 4, 0x06004010u);
    c->imask = 0xC;
    c->r0 = 0x1111;
    c->r4 = 0x4444;
    routine_calls = 0;
    CHECK_EQ(call_bios(t, c, 0x0600010Cu), RL_OK);
    CHECK_EQ(routine_calls, 1);
    CHECK_EQ(c->r0, 0x1111u);
    CHECK_EQ(c->r4, 0x4444u);
    CHECK_EQ(c->r15, 0x06003000u);
    CHECK_EQ(c->imask, 0);
    CHECK_EQ(c->sr & 1u, 1u);
    satt_free(t);
}

TEST(saturn_hle_bios_clock_change)
{
    satt *t = boot_cpus();
    CHECK(t != NULL);
    rl_saturn_image img = image();
    CHECK(rl_saturn_boot(t->m, &img) != 0);
    rl_ctx *c = t->t[0]->ctx;
    uint64_t before = satt_now(t);
    c->r4 = 1;
    CHECK_EQ(call_bios(t, c, 0x06000320u), RL_OK);
    CHECK(t->m->smpc.dotsel352);
    CHECK_EQ(rl_saturn_load(t->m, 0x06000324u, 4), 1u);
    CHECK(satt_now(t) >= before + 100000u * (RL_SATURN_HZ_NTSC_352 / 1000000u));
    CHECK_EQ(rl_saturn_hz(t->m), RL_SATURN_HZ_NTSC_352);
    satt_free(t);
}

enum { LOG_MAX = 4096 };

static struct {
    satt *t;
    uint64_t tick[LOG_MAX];
    uint8_t who[LOG_MAX];
    int n;
    int slave_runs;
    int slave_steps;
    bool quit;
    bool slave_done;
    bool parked_seen;
    uint64_t sshon_done;
    uint64_t first_slave;
} D;

static void note(unsigned cpu)
{
    if (D.n < LOG_MAX) {
        D.tick[D.n] = rl_sched_now(D.t->k[cpu]);
        D.who[D.n] = (uint8_t)cpu;
        D.n++;
    }
}

static uint64_t slave_code(rl_ctx *c, uint8_t *mem)
{
    rl_saturn *m = D.t->m;
    D.slave_runs++;
    if (!D.first_slave)
        D.first_slave = rl_sched_now(D.t->k[1]);
    for (;;) {
        uint32_t v = rl_saturn_read(m, RL_SATURN_SLAVE, 0x06008004u, 4);
        rl_saturn_write(m, RL_SATURN_SLAVE, 0x06008004u, 4, v + 1u);
        note(RL_SATURN_SLAVE);
        D.slave_steps++;
        if (D.quit) {
            D.slave_done = true;
            return RL_OK;
        }
        c->time.budget -= 37;
        if (c->time.budget <= 0) {
            int r = rl_sync(c, mem, 0x06004000u);
            if (r != RL_OK)
                return (uint64_t)r;
        }
    }
}

static void master_step(rl_sched_cpu *k, uint32_t i)
{
    rl_saturn *m = D.t->m;
    rl_sched_stall(k, 41);
    if (rl_sched_clock(k)->budget <= 0)
        rl_sched_run(k);
    rl_saturn_write(m, RL_SATURN_MASTER, 0x06008000u, 4, i);
    note(RL_SATURN_MASTER);
}

static void command(rl_sched_cpu *k, uint8_t cmd)
{
    rl_saturn *m = D.t->m;
    while (rl_saturn_read(m, RL_SATURN_MASTER, 0x20100063u, 1) & 1u)
        master_step(k, 0);
    rl_saturn_write(m, RL_SATURN_MASTER, 0x20100063u, 1, 1);
    rl_saturn_write(m, RL_SATURN_MASTER, 0x2010001Fu, 1, cmd);
    uint32_t i = 0;
    while (rl_saturn_read(m, RL_SATURN_MASTER, 0x20100063u, 1) & 1u)
        master_step(k, i++);
}

static void master_body(rl_sched_cpu *k, void *arg)
{
    bool park = arg != NULL;
    rl_saturn *m = D.t->m;
    rl_sched_run(k);
    rl_saturn_store(m, 0x06000250u, 4, 0x06004000u);
    for (uint32_t i = 0; i < 50; i++)
        master_step(k, i);
    command(k, 0x02);
    D.sshon_done = rl_sched_now(k);
    for (uint32_t i = 0; i < 400; i++)
        master_step(k, i);
    if (park) {
        command(k, 0x03);
        for (uint32_t i = 0; i < 200; i++)
            master_step(k, i);
        int steps = D.slave_steps;
        for (uint32_t i = 0; i < 400; i++)
            master_step(k, i);
        D.parked_seen = D.slave_steps == steps && !rl_saturn_slave_on(m);
        command(k, 0x02);
        for (uint32_t i = 0; i < 200; i++)
            master_step(k, i);
    }
    D.quit = true;
    while (!D.slave_done)
        (void)rl_saturn_read(m, RL_SATURN_MASTER, 0x06008004u, 4), master_step(k, 0);
    rl_saturn_stop(m);
    rl_sched_leave(k);
}

static const rl_fn_entry dual_fns[] = {{0x06004000u, 2, 0, slave_code}};

static int run_dual(bool park)
{
    memset(&D, 0, sizeof D);
    D.t = satt_new(NULL, true, dual_fns, 1);
    if (!D.t)
        return -1;
    if (rl_saturn_spawn_slave(D.t->m) != 0 || rl_sched_spawn(D.t->k[0], master_body, park ? (void *)1 : NULL) != 0)
        return -1;
    return rl_sched_main(D.t->s);
}

static bool in_order(void)
{
    for (int i = 1; i < D.n; i++)
        if (D.tick[i] < D.tick[i - 1])
            return false;
    return true;
}

TEST(saturn_sshon_starts_the_slave_and_both_run_in_order_on_shared_ram)
{
    CHECK_EQ(run_dual(false), 0);
    CHECK_EQ(D.slave_runs, 1);
    CHECK(D.slave_done);
    CHECK(D.first_slave >= D.sshon_done - 41u);
    CHECK(D.slave_steps > 100);
    CHECK_EQ(rl_saturn_load(D.t->m, 0x06008004u, 4), (uint32_t)D.slave_steps);
    int masters = 0, slaves = 0;
    for (int i = 0; i < D.n; i++)
        D.who[i] ? slaves++ : masters++;
    CHECK(masters > 400);
    CHECK_EQ(slaves, D.slave_steps);
    CHECK(in_order());
    CHECK(rl_sched_get_stats(D.t->s)->order_waits > 0);
    satt_free(D.t);
}

TEST(saturn_sshoff_parks_the_slave_and_sshon_restarts_it)
{
    CHECK_EQ(run_dual(true), 0);
    CHECK(D.parked_seen);
    CHECK_EQ(D.slave_runs, 2);
    CHECK(D.slave_done);
    CHECK(in_order());
    CHECK_EQ(rl_saturn_load(D.t->m, 0x06008004u, 4), (uint32_t)D.slave_steps);
    satt_free(D.t);
}

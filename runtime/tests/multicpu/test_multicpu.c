/**
 * @file test_multicpu.c
 * @brief CPU layers of different families in one program: the 68000 with the
 * Z80 (a Genesis-like pair) and the TLCS-900/H with the Z80 (a Neo Geo
 * Pocket-like pair), on a synthetic machine. Each family's descriptor reaches
 * its own contexts, its units go to its own dispatch table, its hooks are its
 * own symbols, and the scheduler interleaves both families by tick.
 */
#include "runner.h"
#include "side.h"

#include <stdlib.h>
#include <unistd.h>

static const rl_guest_desc test_guest = {
    .name = "multicpu-test",
    .page_size = 0x1000,
    .address_bits = 32,
    .tick_hz = 53693175,
};

/** @brief A two-family machine: the primary family's thread and table, the second's. */
typedef struct pair {
    const mc_side *a;
    const mc_side *b;
    uint32_t id_b;
    struct rl_thread *ta;
    struct rl_thread *tb;
    rl_cpu_table table_b;
} pair;

static int pair_boot(pair *p, const mc_side *a, const mc_side *b)
{
    memset(p, 0, sizeof *p);
    p->a = a;
    p->b = b;
    if (rl_core_init(&test_guest, a->cpu()) != 0)
        return -1;
    int id = rl_core_add_cpu(b->cpu());
    if (id <= 0)
        return -1;
    p->id_b = (uint32_t)id;
    rl_units_reset();
    const rl_unit *la[] = {a->unit()};
    if (rl_units_register(la, 1) != 0)
        return -1;
    const rl_unit *lb[] = {b->unit()};
    if (rl_cpu_table_build(p->id_b, lb, 1, &p->table_b) != 0)
        return -1;
    p->ta = rl_thread_alloc();
    p->tb = rl_thread_alloc_cpu(p->id_b);
    if (!p->ta || !p->tb)
        return -1;
    rl_dispatch_own(p->tb->ctx, p->table_b.table, p->table_b.lo, p->table_b.count);
    a->prime(p->ta->ctx);
    b->prime(p->tb->ctx);
    return 0;
}

static void pair_free(pair *p)
{
    rl_thread_free(p->ta);
    rl_thread_free(p->tb);
    rl_cpu_table_free(&p->table_b);
}

static int capture_begin(int fds[2])
{
    fflush(stderr);
    if (pipe(fds) != 0)
        return -1;
    int saved = dup(2);
    dup2(fds[1], 2);
    return saved;
}

static void capture_end(int fds[2], int saved, char *buf, size_t n)
{
    fflush(stderr);
    dup2(saved, 2);
    close(saved);
    close(fds[1]);
    ssize_t got = read(fds[0], buf, n - 1);
    buf[got > 0 ? got : 0] = 0;
    close(fds[0]);
}

static void check_layout(const mc_side *a, const mc_side *b)
{
    pair p;
    CHECK_EQ(pair_boot(&p, a, b), 0);
    CHECK_EQ(rl_core_cpu_count(), 2);
    CHECK(rl_core_cpu() == a->cpu());
    CHECK(rl_core_cpu_at(0) == a->cpu());
    CHECK(rl_core_cpu_at(p.id_b) == b->cpu());
    CHECK(rl_core_cpu_at(p.id_b + 1) == NULL);
    CHECK(rl_ctx_cpu(p.ta->ctx) == a->cpu());
    CHECK(rl_ctx_cpu(p.tb->ctx) == b->cpu());
    CHECK_EQ(rl_ctx_cpu_id(p.ta->ctx), 0);
    CHECK_EQ(rl_ctx_cpu_id(p.tb->ctx), p.id_b);
    CHECK((char *)rl_common(p.ta->ctx) == (char *)p.ta->ctx + a->cpu()->common_offset);
    CHECK((char *)rl_common(p.tb->ctx) == (char *)p.tb->ctx + b->cpu()->common_offset);
    CHECK((char *)rl_ctx_time(p.tb->ctx) == (char *)p.tb->ctx + b->cpu()->time_offset);
    CHECK(rl_common(p.ta->ctx)->thread == p.ta);
    CHECK(rl_common(p.tb->ctx)->thread == p.tb);
    pair_free(&p);
}

TEST(multicpu_each_context_has_its_family_layout)
{
    check_layout(&mc_m68k, &mc_z80);
    check_layout(&mc_tlcs900h, &mc_z80);
    check_layout(&mc_z80, &mc_m68k);
}

TEST(multicpu_one_descriptor_keeps_the_single_cpu_core)
{
    CHECK_EQ(rl_core_init(&test_guest, mc_z80.cpu()), 0);
    CHECK_EQ(rl_core_cpu_count(), 1);
    CHECK(rl_core_cpu_at(1) == NULL);
    struct rl_thread *t = rl_thread_alloc();
    CHECK(t != NULL);
    CHECK(rl_ctx_cpu(t->ctx) == mc_z80.cpu());
    CHECK_EQ(rl_ctx_cpu_id(t->ctx), 0);
    CHECK(rl_thread_alloc_cpu(1) == NULL);
    rl_thread_free(t);
}

TEST(multicpu_add_cpu_refuses_bad_descriptors)
{
    CHECK_EQ(rl_core_init(&test_guest, mc_m68k.cpu()), 0);
    CHECK_EQ(rl_core_add_cpu(NULL), -1);
    rl_cpu_desc bad = *mc_z80.cpu();
    bad.ctx_align = 3;
    CHECK_EQ(rl_core_add_cpu(&bad), -1);
    CHECK_EQ(rl_core_cpu_count(), 1);
    CHECK_EQ(rl_core_add_cpu(mc_z80.cpu()), 1);
    CHECK_EQ(rl_core_add_cpu(mc_tlcs900h.cpu()), 2);
    CHECK_EQ(rl_core_cpu_count(), 3);
    CHECK_EQ(rl_core_init(&test_guest, mc_m68k.cpu()), 0);
    CHECK_EQ(rl_core_cpu_count(), 1);
}

TEST(multicpu_table_refuses_a_unit_of_another_family)
{
    CHECK_EQ(rl_core_init(&test_guest, mc_m68k.cpu()), 0);
    int id = rl_core_add_cpu(mc_z80.cpu());
    CHECK_EQ(id, 1);
    rl_cpu_table t;
    const rl_unit *wrong[] = {mc_m68k.unit()};
    CHECK_EQ(rl_cpu_table_build((uint32_t)id, wrong, 1, &t), -1);
    CHECK(t.table == NULL);
    const rl_unit *right[] = {mc_z80.unit()};
    CHECK_EQ(rl_cpu_table_build((uint32_t)id, right, 1, &t), 0);
    CHECK_EQ(t.lo, mc_z80.work);
    CHECK(t.count >= mc_z80.step - mc_z80.work + 1);
    CHECK(t.table[0] != NULL);
    rl_cpu_table_free(&t);
    CHECK(t.table == NULL);
    CHECK_EQ(rl_cpu_table_build(7, right, 1, &t), -1);
}

static void check_dispatch(const mc_side *a, const mc_side *b)
{
    pair p;
    CHECK_EQ(pair_boot(&p, a, b), 0);
    CHECK_EQ(a->run(p.ta->ctx, a->work), RL_OK);
    CHECK_EQ(b->run(p.tb->ctx, b->work), RL_OK);
    CHECK(a->tag(p.ta->ctx) != 0);
    CHECK(b->tag(p.tb->ctx) != 0);
    CHECK(rl_dispatch_find_ctx(p.tb->ctx, b->work) != NULL);
    CHECK(rl_dispatch_find_ctx(p.tb->ctx, a->work) == NULL);
    CHECK(rl_dispatch_find_ctx(p.ta->ctx, a->work) != NULL);
    pair_free(&p);
}

TEST(multicpu_each_family_runs_its_own_units)
{
    check_dispatch(&mc_m68k, &mc_z80);
    check_dispatch(&mc_tlcs900h, &mc_z80);
}

static void check_stop(const mc_side *a, const mc_side *b, rl_ctx *(*pick)(pair *), const mc_side *who, const char *name,
                       uint32_t id)
{
    pair p;
    CHECK_EQ(pair_boot(&p, a, b), 0);
    rl_ctx *c = pick(&p);
    int fds[2];
    char out[4096];
    int saved = capture_begin(fds);
    CHECK(saved >= 0);
    int rc = who->run(c, who->lost);
    capture_end(fds, saved, out, sizeof out);
    CHECK_EQ(rc, RL_PENDING);
    CHECK(strstr(out, "kind: missed code\n") != NULL);
    char line[64];
    snprintf(line, sizeof line, "\ncpu: %s\ncpu id: %u\n", name, id);
    CHECK(strstr(out, line) != NULL);
    rl_common(c)->pend.kind = RL_PEND_NONE;
    saved = capture_begin(fds);
    CHECK(saved >= 0);
    rc = who->undefined(c, 0x40);
    capture_end(fds, saved, out, sizeof out);
    CHECK_EQ(rc, RL_PENDING);
    CHECK(strstr(out, "kind: undefined instruction\n") != NULL);
    CHECK(strstr(out, line) != NULL);
    rl_common(c)->pend.kind = RL_PEND_NONE;
    pair_free(&p);
}

static rl_ctx *first(pair *p) { return p->ta->ctx; }
static rl_ctx *second(pair *p) { return p->tb->ctx; }

TEST(multicpu_stops_name_the_cpu_that_stopped)
{
    check_stop(&mc_m68k, &mc_z80, second, &mc_z80, "z80", 1);
    check_stop(&mc_m68k, &mc_z80, first, &mc_m68k, "m68k", 0);
    check_stop(&mc_tlcs900h, &mc_z80, second, &mc_z80, "z80", 1);
    check_stop(&mc_tlcs900h, &mc_z80, first, &mc_tlcs900h, "tlcs900h", 0);
}

TEST(multicpu_single_cpu_stop_report_has_no_cpu_id)
{
    CHECK_EQ(rl_core_init(&test_guest, mc_z80.cpu()), 0);
    rl_units_reset();
    const rl_unit *l[] = {mc_z80.unit()};
    CHECK_EQ(rl_units_register(l, 1), 0);
    struct rl_thread *t = rl_thread_alloc();
    CHECK(t != NULL);
    int fds[2];
    char out[4096];
    int saved = capture_begin(fds);
    CHECK(saved >= 0);
    CHECK_EQ(mc_z80.run(t->ctx, mc_z80.lost), RL_PENDING);
    capture_end(fds, saved, out, sizeof out);
    CHECK(strstr(out, "\ncpu: z80\n") != NULL);
    CHECK(strstr(out, "cpu id:") == NULL);
    rl_common(t->ctx)->pend.kind = RL_PEND_NONE;
    rl_thread_free(t);
}

static rl_sched *g_sched;

/** @brief The device every step writes: one entry per write, the CPU's index and the tick. */
static struct {
    uint32_t who[4096];
    uint64_t at[4096];
    int n;
} lg;

static void log_write(rl_device *d, uint64_t addr, uint32_t size, uint64_t value, uint64_t now)
{
    (void)d;
    (void)addr;
    (void)size;
    (void)value;
    rl_sched_cpu *k = rl_sched_current(g_sched);
    if (lg.n < 4096) {
        lg.who[lg.n] = k ? rl_sched_index(k) : UINT32_MAX;
        lg.at[lg.n] = now;
        lg.n++;
    }
}

typedef struct runner {
    const mc_side *side;
    struct rl_thread *t;
    int steps;
    uint32_t index;
    int rc;
} runner;

static void cpu_body(rl_sched_cpu *k, void *arg)
{
    runner *r = arg;
    rl_sched_run(k);
    for (int i = 0; i < r->steps && r->rc == RL_OK; i++)
        r->rc = r->side->run(r->t->ctx, r->side->step);
}

/** @brief Runs both families under one scheduler at ratios ra and rb; the log is in lg. */
static void run_mixed(const mc_side *a, const mc_side *b, uint32_t ra, uint32_t rb, int steps_a, int steps_b,
                      uint64_t *cycles_a, uint64_t *cycles_b)
{
    pair p;
    CHECK_EQ(pair_boot(&p, a, b), 0);
    memset(&lg, 0, sizeof lg);
    rl_sched_config cfg = {.ordered = true, .stack = 256u << 10};
    rl_sched *s = rl_sched_create(&cfg);
    g_sched = s;
    rl_sched_cpu *ka = rl_sched_add_cpu(s, ra);
    rl_sched_cpu *kb = rl_sched_add_cpu(s, rb);
    CHECK(s && ka && kb);
    CHECK_EQ(a->attach(ka, p.ta), 0);
    CHECK_EQ(b->attach(kb, p.tb), 0);
    rl_device d = {.name = "log", .write = log_write, .line = RL_LINE_NONE};
    rl_sched_add_device(s, &d);
    rl_sched_map(s, MC_LOG_ADDR, 1, &d, 0);
    runner r[2] = {{a, p.ta, steps_a, 0, RL_OK}, {b, p.tb, steps_b, 1, RL_OK}};
    CHECK_EQ(rl_sched_spawn(ka, cpu_body, &r[0]), 0);
    CHECK_EQ(rl_sched_spawn(kb, cpu_body, &r[1]), 0);
    CHECK_EQ(rl_sched_main(s), 0);
    CHECK_EQ(r[0].rc, RL_OK);
    CHECK_EQ(r[1].rc, RL_OK);
    *cycles_a = rl_sched_cycles(ka);
    *cycles_b = rl_sched_cycles(kb);
    rl_sched_destroy(s);
    pair_free(&p);
}

static void check_mixed(const mc_side *a, const mc_side *b, uint32_t ra, uint32_t rb)
{
    uint64_t ca, cb, ca2, cb2;
    run_mixed(a, b, ra, rb, 300, 140, &ca, &cb);
    int n = lg.n;
    CHECK_EQ(n, 440);
    CHECK_EQ(ca, 300u * MC_STEP_COST);
    CHECK_EQ(cb, 140u * MC_STEP_COST);
    uint32_t who[440];
    uint64_t at[440];
    memcpy(who, lg.who, sizeof who);
    memcpy(at, lg.at, sizeof at);
    int switches = 0;
    for (int i = 1; i < n; i++) {
        CHECK(at[i] >= at[i - 1]);
        switches += who[i] != who[i - 1];
    }
    CHECK(switches >= 10);
    run_mixed(a, b, ra, rb, 300, 140, &ca2, &cb2);
    CHECK_EQ(lg.n, 440);
    CHECK_EQ(ca2, ca);
    CHECK_EQ(cb2, cb);
    CHECK(!memcmp(who, lg.who, sizeof who));
    CHECK(!memcmp(at, lg.at, sizeof at));
}

TEST(multicpu_scheduler_interleaves_two_families_by_tick)
{
    check_mixed(&mc_m68k, &mc_z80, 7, 15);
    check_mixed(&mc_tlcs900h, &mc_z80, 1, 2);
}

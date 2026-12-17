/**
 * @file test_timer_oracle.c
 * @brief Tick-by-tick reference for the first IRQ from the two video-gated timers.
 */
#include "runner.h"
#include "ps1_int.h"

#define CPU_HZ 33868800ull

typedef struct video_fixture {
    bool pal, interlaced;
    uint32_t div, left, right, shown;
    uint64_t hz, line;
    uint64_t frame_start[3], blank_end[3];
} video_fixture;

static void video_init(video_fixture *v)
{
    v->hz = v->pal ? 106406850u : 107386350u;
    v->line = v->pal ? 6810u : 6825u;
    uint32_t lines = v->pal ? (v->interlaced ? 625u : 628u) : (v->interlaced ? 525u : 526u);
    uint64_t hidden = lines > 2u * v->shown ? lines - 2u * v->shown : 0;
    uint64_t blank = (hidden * v->line * CPU_HZ + 2u * v->hz - 1u) / (2u * v->hz);
    for (uint32_t f = 0; f < 3; f++) {
        v->frame_start[f] = f * v->line * lines * CPU_HZ / (2u * v->hz);
        v->blank_end[f] = v->frame_start[f] + blank;
    }
}

static bool oracle_blank(const video_fixture *v, uint32_t n, uint64_t c)
{
    if (n == 0) {
        if (v->right <= v->left)
            return true;
        uint64_t beam = c * v->hz / CPU_HZ, start = 2u * v->right;
        return beam >= start && (beam - start) % v->line < v->line + 2u * v->left - start;
    }
    if (v->shown == 0)
        return true;
    uint32_t frame = c < v->frame_start[1] ? 0u : c < v->frame_start[2] ? 1u : 2u;
    return c < v->blank_end[frame];
}

static uint64_t oracle_ticks(const video_fixture *v, uint32_t n, bool video_clock, uint64_t c)
{
    if (!video_clock)
        return c;
    uint64_t beam = c * v->hz / CPU_HZ, lines = beam / v->line;
    if (n == 1)
        return lines;
    uint64_t dots = v->pal && v->div == 8 ? 426u : v->line / (2u * v->div);
    return lines * dots + (beam % v->line) / (2u * v->div);
}

static void oracle_edge(uint32_t sync, bool before, bool after, uint32_t *counter, bool *released)
{
    if (before != after) {
        if (sync == 2 || (sync == 1 && after))
            *counter = 0;
        if (sync == 3 && after)
            *released = true;
    }
}

static void run_to(rl_sched_cpu *k, uint64_t c)
{
    uint64_t now = rl_sched_cycles(k);
    CHECK(c >= now);
    rl_sched_stall(k, c - now);
    rl_sched_run(k);
    CHECK_EQ(rl_sched_cycles(k), c);
}

static uint32_t change_video(video_fixture *v, uint32_t n, uint32_t change)
{
    if (change == 1) {
        if (n == 1) {
            v->shown = 260;
            return 0x07000000u | (260u << 10);
        }
        v->left = 100;
        v->right = 1450;
        return 0x06000000u | 100u | (1450u << 12);
    }
    if (change == 2) {
        v->pal = !v->pal;
        v->interlaced = !v->interlaced;
        v->div = 8;
        return 0x08000001u | (v->pal ? 8u : 0u) | (v->interlaced ? 36u : 0u);
    }
    if (change == 3) {
        v->pal = v->interlaced = false;
        return 0;
    }
    v->left = v->right = v->shown = 0;
    return n == 0 ? 0x06000000u : 0x07000000u;
}

typedef struct irq_case {
    uint32_t change, target, initial, bits;
    uint64_t begin;
} irq_case;

static void check_irq_case(uint32_t n, uint32_t sync, bool video_clock, bool pal, bool interlaced, irq_case tc)
{
    rl_ps1 *m = rl_ps1_create();
    rl_sched *s = rl_sched_create(NULL);
    CHECK(m && s);
    rl_sched_cpu *k = rl_sched_add_cpu(s, 1);
    CHECK(k);
    rl_ps1_gp1(m, 0x08000000u | (pal ? 8u : 0u) | (interlaced ? 36u : 0u));
    rl_ps1_attach(m, s, k);
    run_to(k, tc.begin);
    uint32_t reg = RL_PS1_TIMER_BASE + 16u * n, irq = RL_PS1_IRQ_TMR0 << n;
    CHECK(rl_ps1_write(m, reg + 8, 4, tc.target));
    CHECK(rl_ps1_write(m, reg + 4, 4, 1u | (sync << 1) | (video_clock ? 0x100u : 0u) | tc.bits));
    CHECK(rl_ps1_write(m, reg, 4, tc.initial));

    video_fixture v = {.pal = pal, .interlaced = interlaced, .div = 10, .left = 512, .right = 3072, .shown = 240};
    video_init(&v);
    uint32_t counter = tc.initial;
    uint64_t limit = n == 0 ? 90000u : 1450000u;
    uint64_t change_at = tc.begin + (n == 0 ? 1243u : 30123u);
    uint64_t prev = oracle_ticks(&v, n, video_clock, tc.begin), hit = 0;
    bool blank = oracle_blank(&v, n, tc.begin), released = false;
    for (uint64_t c = tc.begin + 1u; c <= limit; c++) {
        uint64_t now = oracle_ticks(&v, n, video_clock, c);
        bool count = (sync == 0 && !blank) || sync == 1 || (sync == 2 && blank) || released;
        if (count && now != prev) {
            counter = (tc.bits & 8u) && counter == tc.target ? 0 : (counter + 1u) & 0xFFFFu;
            if (((tc.bits & 0x10u) && counter == tc.target) || ((tc.bits & 0x20u) && counter == 0xFFFFu)) {
                hit = c;
                break;
            }
        }
        prev = now;
        bool next = oracle_blank(&v, n, c);
        oracle_edge(sync, blank, next, &counter, &released);
        blank = next;
        if (tc.change && c == change_at) {
            run_to(k, c);
            CHECK_EQ(rl_ps1_irq_stat(m) & irq, 0u);
            rl_ps1_gp1(m, change_video(&v, n, tc.change));
            video_init(&v);
            prev = oracle_ticks(&v, n, video_clock, c);
            next = oracle_blank(&v, n, c);
            oracle_edge(sync, blank, next, &counter, &released);
            blank = next;
        }
    }
    run_to(k, hit ? hit - 1u : limit);
    CHECK_EQ(rl_ps1_irq_stat(m) & irq, 0u);
    if (hit) {
        run_to(k, hit);
        CHECK_EQ(rl_ps1_irq_stat(m) & irq, irq);
    }
    rl_ps1_destroy(m);
    rl_sched_destroy(s);
}

TEST(sync_timer_tick_oracle_768_cases)
{
    for (uint32_t n = 0; n < 2; n++) {
        for (uint32_t sync = 0; sync < 4; sync++) {
            for (uint32_t src = 0; src < 2; src++) {
                const uint32_t target = n ? (src ? 19u : 42000u) : (src ? 270u : 1600u);
                const uint32_t higher = n ? (src ? 350u : 58000u) : (src ? 420u : 2900u);
                const irq_case cases[] = {
                    {0, target, 0, 0x10u, 0}, {1, target, 0, 0x10u, 0}, {2, target, 0, 0x10u, 0},
                    {3, target, 0, 0x10u, 0}, {4, target, 0, 0x10u, 0}, {0, higher, 0, 0x10u, 0},
                    {0, 0, 0, 0x18u, 0}, {0, 0, 0xFFFCu, 0x10u, 0}, {0, 0xFFFFu, 0xFFFBu, 0x10u, 0},
                    {0, 123u, 0xFFFBu, 0x20u, 0}, {0, 0xFFFFu, 0, 0x20u, 0}, {0, 1, 0, 0x10u, n ? 165000u : 2000u},
                };
                for (uint32_t mode = 0; mode < 4; mode++)
                    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++)
                        check_irq_case(n, sync, src != 0, (mode & 1u) != 0, (mode & 2u) != 0, cases[i]);
            }
        }
    }
}

TEST(sync_timer_mode_write_replaces_pending_wrap_deadline)
{
    rl_ps1 *m = rl_ps1_create();
    rl_sched *s = rl_sched_create(NULL);
    CHECK(m && s);
    rl_sched_cpu *k = rl_sched_add_cpu(s, 1);
    CHECK(k);
    rl_ps1_attach(m, s, k);
    uint32_t reg = RL_PS1_TIMER_BASE;
    CHECK(rl_ps1_write(m, reg + 8, 4, 2));
    CHECK(rl_ps1_write(m, reg + 4, 4, 0x1Bu));
    CHECK(rl_ps1_write(m, reg, 4, 0xFFFCu));
    CHECK_EQ(m->timer_event[0].when, 6u);
    run_to(k, 2);
    CHECK(rl_ps1_write(m, reg + 4, 4, 0x11Bu)); /* switch to dot clock; clear counter */
    CHECK_EQ(m->timer_event[0].when, 13u);
    run_to(k, 12);
    CHECK_EQ(rl_ps1_irq_stat(m) & RL_PS1_IRQ_TMR0, 0u);
    run_to(k, 13);
    CHECK_EQ(rl_ps1_irq_stat(m) & RL_PS1_IRQ_TMR0, RL_PS1_IRQ_TMR0);
    rl_ps1_destroy(m);
    rl_sched_destroy(s);
}

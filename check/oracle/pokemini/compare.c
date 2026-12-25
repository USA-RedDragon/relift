/**
 * @file compare.c
 * @brief Replays a PokeMini trace (harness.c) against relift's Pokémon Mini
 * machine (runtime/guests/pokemini) and reports the difference in numbers.
 *
 * Every register write is applied at its clock and every read compared with
 * the oracle's value. The interrupt controller is checked on its own: every
 * flag the oracle raised is raised in relift's controller at the same clock,
 * so its register reads and its choice at each interrupt the oracle's CPU
 * took test the controller alone. The timer block is checked on its own
 * too: the flags it raises are paired with the oracle's by source (nearest
 * in time) and their clock errors counted.
 *
 *     pokemini-compare TRACE.bin exact|oracle-rates|oracle [MAX_LISTED]
 *
 * exact runs the timers as the hardware counts (pm_rates_exact).
 * oracle-rates keeps that counting at the rates PokeMini counts at (its
 * oscillator 2 prescalers and 256 Hz timer are approximations). oracle
 * also counts periods as PokeMini does (step_at_once), so what still
 * differs there is neither rate nor period rule.
 *
 * Prints, per register class, reads compared, equal, and for the counters
 * how many differ by one count; per timer source, flags paired, their clock
 * error (max, mean) and flags only one side raised; per interrupt taken,
 * whether relift's controller chose the same source, else why not: the
 * oracle chose by group order ignoring the priority levels, or another
 * source was pending at the same level when the oracle latched its vector.
 * Up to MAX_LISTED mismatched reads and entries are listed.
 */
#include "pokemini.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { CLASSES = 11, SOURCES = 0x20, MAX_EVENTS = 1u << 20 };

static const char *const class_name[CLASSES] = {"system", "rtc",     "timer-config", "irq",   "timer1", "timer2",
                                                "256hz",  "timer3",  "open-bus",     "later", "other"};

static unsigned class_of(uint8_t reg)
{
    if (reg <= 0x02u)
        return 0;
    if (reg >= 0x08u && reg <= 0x0Bu)
        return 1;
    if (reg >= 0x18u && reg <= 0x1Du)
        return 2;
    if (reg >= 0x20u && reg <= 0x2Au)
        return 3;
    if (reg >= 0x30u && reg <= 0x37u)
        return 4;
    if (reg >= 0x38u && reg <= 0x3Fu)
        return 5;
    if (reg == 0x40u || reg == 0x41u)
        return 6;
    if (reg >= 0x48u && reg <= 0x4Fu)
        return 7;
    if (pokemini_io_class(reg) == POKEMINI_IO_OPEN)
        return 8;
    if (pokemini_io_class(reg) == POKEMINI_IO_LATER)
        return 9;
    return 10;
}

static int is_counter(uint8_t reg)
{
    return reg == 0x09u || reg == 0x41u || reg == 0x36u || reg == 0x37u || reg == 0x3Eu || reg == 0x3Fu ||
           reg == 0x4Eu || reg == 0x4Fu;
}

typedef struct events {
    uint64_t *t;
    size_t n;
} events;

static events oracle_ev[SOURCES], ours_ev[SOURCES];

static void push(events *e, uint64_t when)
{
    if (!e->t)
        e->t = malloc(sizeof(uint64_t) * MAX_EVENTS);
    if (e->t && e->n < MAX_EVENTS)
        e->t[e->n++] = when;
}

static void our_irq(void *opaque, uint8_t irq, uint64_t when)
{
    (void)opaque;
    if (irq < SOURCES)
        push(&ours_ev[irq], when);
}

/** @brief The rates PokeMini counts at, in relift's parts: 2^24 / x per clock, times 15625. */
static const pm_rates oracle_rates = {
    .osc1 = {PM_UNIT / 2u, PM_UNIT / 8u, PM_UNIT / 32u, PM_UNIT / 64u, PM_UNIT / 128u, PM_UNIT / 256u,
             PM_UNIT / 1024u, PM_UNIT / 4096u},
    .osc2 = {15625u * (16777216u / 122u), 15625u * (16777216u / 244u), 15625u * (16777216u / 488u),
             15625u * (16777216u / 977u), 15625u * (16777216u / 1953u), 15625u * (16777216u / 3906u),
             15625u * (16777216u / 7812u), 15625u * (16777216u / 15625u)},
    .t256_unit = 16777216u,
    .t256_step = 16777216u / 15625u,
    .step_at_once = 0u,
};

/** @brief oracle_rates with PokeMini's period rule. */
static pm_rates oracle_counting;

static uint8_t group_order_choice(const pm_irq *c)
{
    static const uint8_t order[] = {0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x10,
                                    0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1A, 0x1B, 0x1C, 0x1D, 0x1E, 0x1F};
    for (size_t i = 0; i < sizeof order; i++) {
        if (!pm_irq_active(c, order[i]))
            continue;
        pm_irq one = *c;
        memset(one.act, 0, sizeof one.act);
        pm_irq_raise(&one, order[i]);
        if (pm_irq_pending(&one, NULL))
            return order[i];
    }
    return 0;
}

static uint8_t level_of(const pm_irq *c, uint8_t irq)
{
    pm_irq one = *c;
    memset(one.act, 0, sizeof one.act);
    pm_irq_raise(&one, irq);
    return pm_irq_pending(&one, NULL);
}

static uint64_t gap(const events *e, size_t i)
{
    uint64_t g = UINT64_MAX;
    if (i > 0)
        g = e->t[i] - e->t[i - 1];
    if (i + 1 < e->n && e->t[i + 1] - e->t[i] < g)
        g = e->t[i + 1] - e->t[i];
    return g == UINT64_MAX ? g : g / 2u;
}

static unsigned listed, shown;

static void unpaired(const char *side, unsigned s, uint64_t when)
{
    if (shown++ < listed)
        printf("flag-unpaired side=%s source=0x%02x clock=%llu\n", side, s, (unsigned long long)when);
}

static void pair(unsigned s, uint64_t *paired_total, uint64_t *unpaired_total, uint64_t *max_total, double *sum_total)
{
    events *o = &oracle_ev[s], *u = &ours_ev[s];
    size_t i = 0, j = 0, pairs = 0, only_o = 0, only_u = 0, exact = 0;
    uint64_t max = 0, sum = 0;
    while (i < o->n && j < u->n) {
        uint64_t d = u->t[j] > o->t[i] ? u->t[j] - o->t[i] : o->t[i] - u->t[j];
        if (d <= gap(o, i)) {
            pairs++;
            sum += d;
            exact += d == 0;
            if (d > max)
                max = d;
            i++;
            j++;
        } else if (o->t[i] < u->t[j]) {
            unpaired("oracle", s, o->t[i]);
            only_o++;
            i++;
        } else {
            unpaired("ours", s, u->t[j]);
            only_u++;
            j++;
        }
    }
    for (; i < o->n; i++, only_o++)
        unpaired("oracle", s, o->t[i]);
    for (; j < u->n; j++, only_u++)
        unpaired("ours", s, u->t[j]);
    printf("flags source=0x%02x oracle=%zu ours=%zu paired=%zu exact=%zu max-error=%llu mean-error=%.3f "
           "only-oracle=%zu only-ours=%zu\n",
           s, o->n, u->n, pairs, exact, (unsigned long long)max, pairs ? (double)sum / (double)pairs : 0.0, only_o,
           only_u);
    *paired_total += pairs;
    *unpaired_total += only_o + only_u;
    if (max > *max_total)
        *max_total = max;
    *sum_total += (double)sum;
}

int main(int argc, char **argv)
{
    if (argc < 3 || (strcmp(argv[2], "exact") != 0 && strcmp(argv[2], "oracle-rates") != 0 &&
                     strcmp(argv[2], "oracle") != 0)) {
        fprintf(stderr, "usage: pokemini-compare TRACE.bin exact|oracle-rates|oracle [MAX_LISTED]\n");
        return 2;
    }
    listed = argc > 3 ? (unsigned)strtoul(argv[3], NULL, 0) : 10u;
    FILE *f = fopen(argv[1], "rb");
    if (!f)
        return 1;
    uint8_t *mem = malloc(POKEMINI_MEM_SIZE);
    static pokemini m;
    if (!mem || pokemini_init(&m, mem, NULL, 0) != 0)
        return 1;
    m.timers.irq = our_irq;
    oracle_counting = oracle_rates;
    oracle_counting.step_at_once = 1u;
    if (!strcmp(argv[2], "oracle-rates"))
        m.timers.rates = &oracle_rates;
    else if (!strcmp(argv[2], "oracle"))
        m.timers.rates = &oracle_counting;
    uint64_t reads[CLASSES] = {0}, bad[CLASSES] = {0}, near[CLASSES] = {0};
    uint64_t writes = 0, raised = 0, last = 0;
    uint64_t entries = 0, entry_bad = 0, entry_levels = 0, entry_latch = 0;
    uint8_t r[8];
    while (fread(r, 1, sizeof r, f) == sizeof r) {
        uint64_t t = (uint64_t)r[0] | (uint64_t)r[1] << 8 | (uint64_t)r[2] << 16 | (uint64_t)r[3] << 24;
        last = t;
        switch (r[4]) {
        case 'R': {
            unsigned k = class_of(r[5]);
            m.open_bus = r[7];
            uint8_t v = pokemini_io_read(&m, r[5], t);
            if (k == 9)
                break;
            reads[k]++;
            if (v == r[6])
                break;
            bad[k]++;
            uint8_t d = (uint8_t)(v - r[6]);
            if (is_counter(r[5]) && (d == 1u || d == 0xFFu))
                near[k]++;
            else if (shown++ < listed)
                printf("read-mismatch clock=%llu reg=0x%02x ours=0x%02x oracle=0x%02x class=%s\n",
                       (unsigned long long)t, r[5], v, r[6], class_name[k]);
            break;
        }
        case 'W':
            writes++;
            pokemini_io_write(&m, r[5], r[6], t);
            break;
        case 'A':
            raised++;
            if (r[5] < SOURCES)
                push(&oracle_ev[r[5]], t);
            pokemini_raise(&m, r[5], t);
            break;
        case 'E': {
            pokemini_catch_up(&m, t);
            uint8_t n = 0;
            uint8_t level = pm_irq_pending(&m.irq, &n);
            entries++;
            if (n == r[5])
                break;
            entry_bad++;
            if (group_order_choice(&m.irq) == r[5])
                entry_levels++;
            else if (pm_irq_active(&m.irq, r[5]) && level_of(&m.irq, r[5]) == level)
                entry_latch++;
            else if (shown++ < listed)
                printf("entry-mismatch clock=%llu ours=0x%02x oracle=0x%02x\n", (unsigned long long)t, n, r[5]);
            break;
        }
        default:
            break;
        }
    }
    fclose(f);
    pokemini_catch_up(&m, last);
    uint64_t total = 0, total_bad = 0, total_near = 0;
    for (unsigned k = 0; k < CLASSES; k++) {
        total += reads[k];
        total_bad += bad[k];
        total_near += near[k];
        if (reads[k])
            printf("reads class=%s compared=%llu equal=%llu off-by-one-count=%llu other=%llu\n", class_name[k],
                   (unsigned long long)reads[k], (unsigned long long)(reads[k] - bad[k]),
                   (unsigned long long)near[k], (unsigned long long)(bad[k] - near[k]));
    }
    printf("reads total compared=%llu equal=%llu off-by-one-count=%llu other=%llu writes=%llu flags-raised=%llu\n",
           (unsigned long long)total, (unsigned long long)(total - total_bad), (unsigned long long)total_near,
           (unsigned long long)(total_bad - total_near), (unsigned long long)writes, (unsigned long long)raised);
    uint64_t paired = 0, unpaired = 0, max = 0;
    double sum = 0;
    for (unsigned s = 0x05; s <= 0x0E; s++)
        if (oracle_ev[s].n || ours_ev[s].n)
            pair(s, &paired, &unpaired, &max, &sum);
    printf("flags total paired=%llu unpaired=%llu max-error=%llu mean-error=%.3f\n", (unsigned long long)paired,
           (unsigned long long)unpaired, (unsigned long long)max, paired ? sum / (double)paired : 0.0);
    printf("entries compared=%llu equal=%llu group-order=%llu latched-early=%llu other=%llu\n",
           (unsigned long long)entries, (unsigned long long)(entries - entry_bad), (unsigned long long)entry_levels,
           (unsigned long long)entry_latch, (unsigned long long)(entry_bad - entry_levels - entry_latch));
    free(mem);
    return 0;
}

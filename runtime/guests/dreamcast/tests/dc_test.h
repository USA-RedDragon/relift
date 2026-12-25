/**
 * @file dc_test.h
 * @brief A Dreamcast machine on a one-CPU scheduler for the device tests,
 * with a stop hook that records the last stop instead of exiting.
 */
#ifndef RELIFT_DC_TEST_H
#define RELIFT_DC_TEST_H

#include "dc.h"

#include <string.h>

/** @brief The machine, its scheduler and the last stop it reported. */
typedef struct dct {
    rl_sched *s;
    rl_sched_cpu *k;
    rl_dc *m;
    char kind[64];
    char msg[256];
    unsigned stops;
} dct;

static inline void dct_stop(void *user, const char *kind, const char *msg)
{
    dct *t = user;
    strncpy(t->kind, kind, sizeof t->kind - 1);
    strncpy(t->msg, msg, sizeof t->msg - 1);
    t->stops++;
}

/** @brief Creates the machine with cable, attached at tick 0, the INTC line in the CPU's mask. */
static inline void dct_new(dct *t, rl_dc_cable cable)
{
    memset(t, 0, sizeof *t);
    t->s = rl_sched_create(NULL);
    t->k = rl_sched_add_cpu(t->s, 1);
    t->m = rl_dc_create(cable);
    rl_dc_set_stop(t->m, dct_stop, t);
    rl_dc_attach(t->m, t->s, t->k);
    rl_sched_set_mask(t->k, 1ull << RL_DC_LINE_INTC);
}

/** @brief Frees the machine and the scheduler. */
static inline void dct_free(dct *t)
{
    rl_dc_destroy(t->m);
    rl_sched_destroy(t->s);
}

/** @brief Moves the CPU n SH-4 cycles on and runs the events due. */
static inline void dct_advance(dct *t, uint64_t n)
{
    rl_sched_stall(t->k, n);
    (void)rl_sched_run(t->k);
}

/** @brief True when the INTC line is raised at the CPU. */
static inline bool dct_line(const dct *t) { return rl_sched_pending(t->k) >> RL_DC_LINE_INTC & 1u; }

/** @brief True when the last stop had this kind; clears the record. */
static inline bool dct_stopped(dct *t, const char *kind)
{
    bool hit = t->stops && strcmp(t->kind, kind) == 0;
    t->stops = 0;
    t->kind[0] = 0;
    return hit;
}

#endif

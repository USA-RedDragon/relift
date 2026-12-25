/**
 * @file satt.h
 * @brief The test fixture of the Saturn machine: an ordered scheduler with
 * both SH-2s, the machine on it, and optional SH layer threads bound to the
 * CPUs with hand-written entry blocks registered as the program's code.
 */
#ifndef RELIFT_SATURN_SATT_H
#define RELIFT_SATURN_SATT_H

#define RL_CODE_WINDOWS 1
#include "runner.h"
#include "saturn_int.h"

typedef struct satt {
    rl_sched *s;
    rl_sched_cpu *k[2];
    rl_saturn *m;
    struct rl_thread *t[2];
    uint8_t mem[16];
} satt;

/** @brief A machine on a fresh scheduler, cfg NULL for the defaults; threads true binds SH layer threads to both CPUs. */
satt *satt_new(const rl_saturn_config *cfg, bool threads, const rl_fn_entry *fns, uint32_t nfns);
void satt_free(satt *t);
/** @brief Moves both CPUs to tick and runs the events due by then. */
void satt_to(satt *t, uint64_t tick);
/** @brief The master's tick. */
uint64_t satt_now(satt *t);
/** @brief Master accesses. */
uint32_t satt_r(satt *t, uint32_t addr, uint32_t size);
void satt_w(satt *t, uint32_t addr, uint32_t size, uint32_t v);
/** @brief SMPC byte register reg (0 to 63) by the master. */
uint8_t satt_smpc(satt *t, uint32_t reg);
void satt_smpc_w(satt *t, uint32_t reg, uint8_t v);
/** @brief Issues SMPC command cmd as the manual's flow does: SF set, then COMREG. */
void satt_cmd(satt *t, uint8_t cmd);

#endif

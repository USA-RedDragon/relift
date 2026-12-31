/** @file fast_writer.h
 * @brief Bounded authored AGC history. Not a lease or permission to read. */
#ifndef RL_ORBIS_FAST_WRITER_H
#define RL_ORBIS_FAST_WRITER_H

#include "fast_relocation.h"
#include <stdatomic.h>

enum { RL_FAST_WRITER_LIMIT = 64, RL_FAST_ES_LO = 0x2cc8 };

/** @brief One isolated authored session from before the first creation. Begin
 * and reset quiescently. No aliases, remapping, external readers/writers,
 * callback mutations or overlapping publication. Serialize each PM4 object;
 * separate queues may read concurrently. Attach before the first packet.
 * No live caller. Reset before relinquishing exclusion. */
bool rl_fast_writer_begin(void);
void rl_fast_writer_reset(void);
bool rl_fast_writer_attach(rl_orbis_pm4 *p);

/** @brief Zero the receipt, then supply only creation and writer metadata on
 * success. Fill the four sealed spans independently before relocation. */
const char *rl_fast_writer_snapshot(const rl_orbis_pm4 *p, rl_fast_creation *out);

/** @brief Internal AGC, VM and packet hooks. No guest access or callbacks. */
extern atomic_bool rl_fast_writer_active;
void rl_fast_writer_created(uint64_t base, uint32_t size, uint64_t code, uint32_t length,
                            uint64_t sh, unsigned stage);
void rl_fast_writer_overwrite(uint64_t addr, size_t bytes);
void rl_fast_writer_stop(void);
bool rl_fast_writer_packet(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k);

/** @brief Private one-shot linear walk. Begin on a fresh attached queue;
 * finish even on failure. No other session user until reset. */
const char *rl_fast_writer_guard(rl_orbis_pm4 *p, uint64_t addr, rl_fast_words stream, uint64_t mapping);
const char *rl_fast_writer_finish(rl_orbis_pm4 *p, rl_fast_words stream);
void rl_fast_writer_reject(const char *reason);
/** @brief Watch a whole command or pair span before reading. Return the
 * creation cutoff. Any watched mutation invalidates the shared session. */
uint64_t rl_fast_writer_watch(uint64_t session, uint64_t addr, uint64_t dwords);
void rl_fast_writer_table(rl_orbis_pm4 *p, uint32_t reg, uint64_t command, uint64_t source, uint64_t before);
void rl_fast_writer_set(rl_orbis_pm4 *p, uint32_t reg, uint32_t count, const rl_orbis_pm4_packet *packet);

#endif
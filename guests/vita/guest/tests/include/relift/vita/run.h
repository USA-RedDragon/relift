/**
 * @file relift/vita/run.h
 * @brief The entries lifted code of a PS Vita module calls besides
 * relift/arm32/abi.h (guests/vita/guest, frontend.rs), declared for the
 * compile test until the runtime's Vita layer provides them.
 */
#ifndef RELIFT_VITA_RUN_H
#define RELIFT_VITA_RUN_H

#include <relift/arm32/abi.h>

/** @brief An import stub's call: runs the function lib_nid/fn_nid names, or stops with a report naming both NIDs. */
int rl_vita_import(rl_ctx *c, uint8_t *mem, uint32_t lib_nid, uint32_t fn_nid, uint32_t stub);
/** @brief SVC #code (bit 8 set in Thumb state). */
int rl_vita_svc(rl_ctx *c, uint8_t *mem, uint32_t code);
/** @brief An instruction whose condition failed: goes on at next. */
int rl_vita_cond_fail(rl_ctx *c, uint8_t *mem, uint64_t next);
/** @brief LDREX of n bytes at a. */
uint64_t rl_vita_excl_load(rl_ctx *c, uint8_t *mem, uint32_t a, unsigned n);
/** @brief STREX of n bytes of v at a: 0 when it stored. */
uint32_t rl_vita_excl_store(rl_ctx *c, uint8_t *mem, uint32_t a, unsigned n, uint64_t v);
/** @brief CLREX. */
void rl_vita_clrex(rl_ctx *c, unsigned g);
/** @brief YIELD. */
void rl_vita_yield(rl_ctx *c, unsigned g);
/** @brief WFE. */
void rl_vita_wfe(rl_ctx *c, unsigned g);
/** @brief WFI. */
void rl_vita_wfi(rl_ctx *c, unsigned g);
/** @brief SEV. */
void rl_vita_sev(rl_ctx *c, unsigned g);
/** @brief MRC with register key k. */
uint32_t rl_vita_cp_read(rl_ctx *c, uint32_t k);
/** @brief MCR with register key k. */
void rl_vita_cp_write(rl_ctx *c, uint32_t k, uint32_t v, unsigned g);
/** @brief MRRC with register key k. */
uint64_t rl_vita_cp_read64(rl_ctx *c, uint32_t k);
/** @brief MCRR with register key k. */
void rl_vita_cp_write64(rl_ctx *c, uint32_t k, uint64_t v, unsigned g);
/** @brief TPIDRURO: the running thread's TLS pointer. */
uint32_t rl_vita_tls(rl_ctx *c);
/** @brief VMRS from FPEXC. */
uint32_t rl_vita_fpexc_read(rl_ctx *c);
/** @brief VMSR to FPEXC. */
void rl_vita_fpexc_write(rl_ctx *c, uint32_t v, unsigned g);
/** @brief A VFP short-vector mode the block was not lifted for: stops with a report. */
int rl_vita_vfp_vector(rl_ctx *c, uint8_t *mem, uint64_t pc, uint32_t insn);
/** @brief The single-precision square root of the bit pattern a. */
static inline uint32_t rl_vita_fsqrt32(uint32_t a)
{
    float f;
    memcpy(&f, &a, sizeof f);
    f = __builtin_sqrtf(f);
    memcpy(&a, &f, sizeof a);
    return a;
}
/** @brief The double-precision square root of the bit pattern a. */
static inline uint64_t rl_vita_fsqrt64(uint64_t a)
{
    double f;
    memcpy(&f, &a, sizeof f);
    f = __builtin_sqrt(f);
    memcpy(&a, &f, sizeof a);
    return a;
}

#endif

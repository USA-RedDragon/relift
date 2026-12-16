/**
 * @file run.h
 * @brief What lifted GameCube code calls besides the PowerPC layer
 * (relift/ppc/abi.h): the CPU's accesses outside MEM1's cached window,
 * which go to the machine, and the halt of a branch to itself.
 */
#ifndef RELIFT_GC_RUN_H
#define RELIFT_GC_RUN_H

#include <relift/ppc/abi.h>

/** @brief The OSLink-patched halfword of a statically lifted D-form operation.
 */
static inline uint32_t rl_gc_rel_imm(const uint8_t *mem, uint32_t pc)
{
    return (uint32_t)mem[pc + 2u] << 8 | mem[pc + 3u];
}

/** @brief Resolve a relocated REL24 field. The branch kind and LK are static.
 */
static inline uint32_t rl_gc_rel_branch(const uint8_t *mem, uint32_t pc)
{
    uint32_t field = ((uint32_t)(mem[pc] & 3u) << 24) | ((uint32_t)mem[pc + 1u] << 16) | (rl_gc_rel_imm(mem, pc) & 0xfffcu);
    return pc + ((field ^ 0x02000000u) - 0x02000000u);
}

/**
 * @brief A CPU read of size (1, 2 or 4) bytes at addr that the address map
 * gives to the machine (MEM1's uncached window, the device registers). The
 * bytes come back in memory order, the first in the low byte (docs/abi.md
 * section 13).
 */
RL_RUNTIME_API uint64_t rl_gc_cpu_read(rl_ctx *c, uint8_t *mem, uint64_t addr, uint32_t size);

/** @brief A CPU write of size bytes of value (memory order, the first in the low byte) at addr, as rl_gc_cpu_read. */
RL_RUNTIME_API void rl_gc_cpu_write(rl_ctx *c, uint8_t *mem, uint64_t addr, uint32_t size, uint64_t value);

/** @brief Advance devices at the first RAM access of a paired instruction. */
RL_RUNTIME_API void rl_gc_psq_clock(void);

/** @brief One cached float lane, preserving signed zero and signaling NaNs. */
static inline uint64_t rl_gc_psq_read(const uint8_t *mem, uint32_t addr)
{
    uint32_t x = __builtin_bswap32(rl_ld32(mem, addr));
    uint64_t sign = (uint64_t)(x >> 31) << 63;
    unsigned e = (x >> 23) & 255u;
    uint32_t f = x & 0x7fffffu;
    if (RL_UNLIKELY(!e)) {
        if (!f)
            return sign;
        unsigned shift = (unsigned)__builtin_clz(f) - 8u;
        return sign | ((uint64_t)(897u - shift) << 52) | ((uint64_t)((f << shift) & 0x7fffffu) << 29);
    }
    return sign | ((uint64_t)(e == 255 ? 2047 : e + 896) << 52) | ((uint64_t)f << 29);
}

/** @brief Gekko float store truncates the bits and flushes tiny values, not a C cast. */
static inline void rl_gc_psq_write(uint8_t *mem, uint32_t addr, uint64_t x)
{
    uint32_t v = (uint32_t)(x >> 32) & 0x80000000u;
    if (((x >> 52) & 2047u) > 896u)
        v |= ((uint32_t)(x >> 32) & 0x40000000u) | ((uint32_t)(x >> 29) & 0x3fffffffu);
    rl_st32(mem, addr, __builtin_bswap32(v));
}

/**
 * @brief ppc.load_if over the address map (the quantized loads): the bytes
 * bytes (at most 8) at addr as a big-endian number when cond is set, else 0;
 * the machine's devices answer addresses outside MEM1's cached window.
 */
RL_RUNTIME_API rl_u128 rl_gc_load_if(rl_ctx *c, uint8_t *mem, unsigned cond, uint64_t addr, unsigned bytes);

/** @brief ppc.store_if over the address map (the quantized stores): the low bytes bytes of v, big-endian, at addr when cond is set. */
RL_RUNTIME_API void rl_gc_store_if(rl_ctx *c, uint8_t *mem, unsigned cond, uint64_t addr, rl_u128 v, unsigned bytes);

/**
 * @brief The trap of a branch to itself (`b .`) with interrupts off: the
 * CPU can never leave it, so the run ends there (RL_PENDING with an exit
 * of the process, status 0).
 */
RL_RUNTIME_API int rl_gc_halt(rl_ctx *c, uint8_t *mem);

/**
 * @brief After an MSR write: budget, or 0 when the write lets an interrupt
 * already pending in (MSR[EE] set with the external line raised or the
 * decrementer's request waiting), so the sync point after the instruction
 * takes it there, at the next instruction (the Gekko frontend's
 * gc.msr_written).
 */
RL_RUNTIME_API int64_t rl_gc_msr_written(rl_ctx *c, int64_t budget);

/**
 * @brief Charge complete repetitions of a stable lwz/cmplwi/beq poll.
 * Only this CPU can change cached RAM between scheduler events. Budget
 * includes the current load. Leave a full trip plus the partial trip so
 * CR0 is set normally even when the event lands just after a load.
 */
static inline int64_t rl_gc_poll_budget(int64_t budget, uint64_t addr, uint64_t word)
{
    if (word || addr < 0x80000000u || addr > 0x817ffffcu || budget < 6)
        return budget;
    return 3 + budget % 3;
}

#endif

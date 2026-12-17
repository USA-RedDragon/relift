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

static inline int rl_gc_ps_input(uint64_t x)
{
    unsigned e = (unsigned)(x >> 52) & 2047u;
    return !(x << 1) || (e - 897u <= 253u && !(x & 0x1fffffffu));
}

static inline double rl_gc_ps_double(uint64_t u)
{
    double x;
    memcpy(&x, &u, 8);
    return x;
}

/* Widened normal singles have at most 24 significant bits, so their
 * product is exact in binary64. An inexact sum can affect single rounding
 * or FI/FR only on a single boundary or midpoint. Test the residual there
 * and leave ambiguous cases to the full operation, never double-round. */
static inline int rl_gc_ps_lane(unsigned kind, uint64_t a, uint64_t c, uint64_t b, uint64_t *out, unsigned *flags)
{
    if (!rl_gc_ps_input(a) || !rl_gc_ps_input(c) || (kind && !rl_gc_ps_input(b)))
        return 0;
    double p = rl_gc_ps_double(a) * rl_gc_ps_double(c);
    double q = kind ? rl_gc_ps_double(b) : 0.0;
    double s = kind ? p + q : p;
    uint64_t bits;
    memcpy(&bits, &s, 8);
    if (!(bits << 1)) {
        *flags = 0;
        *out = bits;
        return 1;
    }
    unsigned e = (unsigned)(bits >> 52) & 2047u;
    if (e - 897u >= 253u)
        return 0;
    const uint64_t unit = UINT64_C(1) << 29;
    uint64_t tail = bits & (unit - 1);
    if (kind && !(tail & (unit / 2 - 1))) {
        double big = __builtin_fabs(p) >= __builtin_fabs(q) ? p : q;
        double small = __builtin_fabs(p) >= __builtin_fabs(q) ? q : p;
        if (s - big != small)
            return 0;
    }
    unsigned up = tail > unit / 2 || (tail == unit / 2 && (bits & unit));
    *out = (bits - tail) + (up ? unit : 0);
    *flags = (up << 18) | ((tail != 0) << 17);
    return 1;
}

/** @brief Commit a normal-range pair only after both lanes succeed. The
 * first lane supplies FPRF, FI, FR and the inexact sticky exception. */
static inline int rl_gc_ps(unsigned kind, uint64_t a0, uint64_t a1, uint64_t c0, uint64_t c1, uint64_t b0, uint64_t b1, uint64_t *d0, uint64_t *d1, uint32_t *fpscr)
{
    unsigned flags, unused;
    uint64_t x, y;
    uint32_t f = *fpscr;
    if ((f & 0xff) || !rl_gc_ps_lane(kind, a0, c0, b0, &x, &flags) || !rl_gc_ps_lane(kind, a1, c1, b1, &y, &unused))
        return 0;
    unsigned cc = x << 1 ? (x >> 63 ? 8 : 4) : (x >> 63 ? 18 : 2);
    if ((flags & 0x20000) && !(f & 0x2000000))
        f |= 0x82000000u;
    f = (f & ~0x6007f000u) | ((f & 0x1f80700) ? 0x20000000u : 0) | flags | (cc << 12);
    *fpscr = f;
    *d0 = x;
    *d1 = y;
    return 1;
}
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
 * gc.msr_written). msr is the value written: lifted code stores an
 * instruction's registers after its intrinsics, so c->msr still holds the
 * old value here. The v2 symbol takes the written value explicitly; older
 * two-argument emitted objects must be re-emitted (they fail to link).
 */
RL_RUNTIME_API int64_t rl_gc_msr_written_v2(rl_ctx *c, int64_t budget, uint64_t msr);

/**
 * @brief After rfi writes msr: as rl_gc_msr_written_v2 outside an interrupt entry.
 * Inside a clocked entry, preserve deadline minus budget and return 0 to force
 * the RFI exit sync. That sync accounts the Tick and devices, then returns a
 * private close to unwind lifted callers. The run layer retires the entry and
 * pumps pending interrupts before publishing any final return/redirect target
 * (the Gekko frontend's gc.rfi_written).
 */
RL_RUNTIME_API int64_t rl_gc_rfi_written(rl_ctx *c, int64_t budget, uint64_t msr);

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

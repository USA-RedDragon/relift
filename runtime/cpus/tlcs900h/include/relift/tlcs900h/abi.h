/**
 * @file relift/tlcs900h/abi.h
 * @brief Runtime ABI contract between relift-emitted C for TLCS-900/H guest
 * code and the relift C runtime: the register context, the guest cycle clock,
 * dispatch, the interrupt model and the entries lifted code calls.
 *
 * Every lifted translation unit for a TLCS-900/H guest includes this header
 * and nothing else from the runtime; it includes relift/abi_core.h, the
 * CPU-neutral half. Any change to a type, layout, signature or constant here
 * bumps RL_ABI_VERSION.
 *
 * Guest addresses that name lifted code are 24-bit instruction addresses and
 * two synthetic ranges (cpus/tlcs900h/src/lift): the address of a conditional
 * CALL or RET plus RL_TLCS900H_HALF is the block of its taken case, and
 * RL_TLCS900H_ENTRY plus n (0 to 63) is the interrupt entry of vector 4n,
 * which pushes ret and SR, counts INTNEST up and goes through the table at
 * 0xFFFF00.
 */
#ifndef RELIFT_TLCS900H_ABI_H
#define RELIFT_TLCS900H_ABI_H

#include <relift/abi_core.h>

/** @brief The entries lifted code calls by their plain names are this CPU layer's own symbols, so layers of
 * several CPU families link into one program. */
#define rl_dispatch_miss rl_tlcs900h_dispatch_miss
#define rl_dispatch_jump_miss rl_tlcs900h_dispatch_jump_miss
#define rl_undefined rl_tlcs900h_undefined
#define rl_trap rl_tlcs900h_trap

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/** @brief Added to the address of a conditional CALL or RET: the block of its taken case. */
#define RL_TLCS900H_HALF 0x1000000u
/** @brief The address of the interrupt entry blocks: this plus the vector divided by 4. */
#define RL_TLCS900H_ENTRY 0x2000000u
/** @brief The number of interrupt entries. */
#define RL_TLCS900H_ENTRIES 64u
/** @brief The 24-bit address mask of the bus. */
#define RL_TLCS900H_ADDR_MASK 0xFFFFFFu

/** @brief The scheduler line the CPU layer raises while a request can be taken (an interrupt or a micro-DMA start). */
#define RL_TLCS900H_LINE 0u

/** @brief rl_tlcs900h_source.flags: the source is non-maskable (NMI): taken at level 7 whatever IFF is. */
#define RL_TLCS900H_SRC_NMI 1u
/** @brief rl_tlcs900h_source.flags: the source cannot start a micro-DMA channel. */
#define RL_TLCS900H_SRC_NO_DMA 2u

/** @brief One interrupt source of the machine with a request pending. */
typedef struct rl_tlcs900h_source {
    /** @brief Its vector: the offset of its entry in the table at 0xFFFF00, a multiple of 4. */
    uint8_t vector;
    /** @brief Its interrupt level: 1 to 6, 0 or 7 for a maskable source that is disabled. */
    uint8_t level;
    /** @brief RL_TLCS900H_SRC_* bits. */
    uint8_t flags;
} rl_tlcs900h_source;

/**
 * @brief The machine's interrupt sources and bus, as the TLCS-900/H layer
 * sees them. The guest layer fills one in and gives it to rl_tlcs900h_attach;
 * it must outlive the thread. After any change of a source (a request, its
 * enable or level) the machine calls rl_tlcs900h_update.
 */
typedef struct rl_tlcs900h_ints {
    /** @brief Passed to every callback. */
    void *opaque;
    /**
     * @brief Fills out with up to max sources that are enabled and have a request, lowest precedence first: of two
     * sources at one level the later one is taken. Returns the count.
     */
    unsigned (*pending)(void *opaque, rl_tlcs900h_source *out, unsigned max);
    /** @brief The CPU took the request of vector, for an interrupt or a micro-DMA transfer: the machine clears it as its trigger mode says. */
    void (*ack)(void *opaque, uint8_t vector);
    /** @brief The count of micro-DMA channel ch reached 0: the machine requests its end-of-transfer interrupt (INTTC). Optional. */
    void (*dma_end)(void *opaque, unsigned ch);
    /** @brief A micro-DMA read of size bytes (1, 2 or 4) at the 24-bit addr. NULL reads the memory window. */
    uint32_t (*read)(void *opaque, uint32_t addr, unsigned size);
    /** @brief A micro-DMA write. NULL writes the memory window. */
    void (*write)(void *opaque, uint32_t addr, unsigned size, uint32_t value);
    /**
     * @brief The bus speed by 256-byte page of the 24-bit space (65536 entries): the clocks of one bus cycle in the
     * low 7 bits, RL_TLCS900H_BUS_WORD for a 16-bit bus. With it the clock follows ares's prefetch queue and wait
     * states (rl_tlcs900h_spend and the others); NULL is a bus whose accesses and fetches take no clocks of their own.
     */
    const uint8_t *speed;
} rl_tlcs900h_ints;

/** @brief rl_tlcs900h_ints.speed: the page has a 16-bit bus (an aligned word is one bus cycle). */
#define RL_TLCS900H_BUS_WORD 0x80u

/**
 * @brief Guest thread context. One per guest thread, allocated by the runtime.
 *
 * Holds the architectural state at every call boundary (docs/abi.md, "Locals
 * and the context"). xwa to xhl are the live bank, the one rfp selects;
 * b0xwa to b3xhl hold each bank while it is not the live one. f is the flag
 * byte as the CPU has it (bit 7 S, 6 Z, 4 H, 2 V, 1 N, 0 C) and sa to ca are
 * the flags of F'. dmam has the count (DMAC) in its low half and the mode
 * (DMAM) in bits 16 to 23. ret is the address an interrupt entry returns to,
 * which the runtime stores before it runs one; dmav are the micro-DMA start
 * vectors (0: the channel is off); iff_next is the level IFF takes once an
 * entry block has pushed SR, and iff_due says one is waiting.
 */
struct rl_ctx {
    /** @brief XWA of the live bank. */
    uint32_t xwa;
    /** @brief XBC of the live bank. */
    uint32_t xbc;
    /** @brief XDE of the live bank. */
    uint32_t xde;
    /** @brief XHL of the live bank. */
    uint32_t xhl;
    /** @brief XIX. */
    uint32_t xix;
    /** @brief XIY. */
    uint32_t xiy;
    /** @brief XIZ. */
    uint32_t xiz;
    /** @brief XSP. */
    uint32_t xsp;
    /** @brief Bank 0 XWA while bank 0 is not live. */
    uint32_t b0xwa;
    /** @brief Bank 0 XBC. */
    uint32_t b0xbc;
    /** @brief Bank 0 XDE. */
    uint32_t b0xde;
    /** @brief Bank 0 XHL. */
    uint32_t b0xhl;
    /** @brief Bank 1 XWA while bank 1 is not live. */
    uint32_t b1xwa;
    /** @brief Bank 1 XBC. */
    uint32_t b1xbc;
    /** @brief Bank 1 XDE. */
    uint32_t b1xde;
    /** @brief Bank 1 XHL. */
    uint32_t b1xhl;
    /** @brief Bank 2 XWA while bank 2 is not live. */
    uint32_t b2xwa;
    /** @brief Bank 2 XBC. */
    uint32_t b2xbc;
    /** @brief Bank 2 XDE. */
    uint32_t b2xde;
    /** @brief Bank 2 XHL. */
    uint32_t b2xhl;
    /** @brief Bank 3 XWA while bank 3 is not live. */
    uint32_t b3xwa;
    /** @brief Bank 3 XBC. */
    uint32_t b3xbc;
    /** @brief Bank 3 XDE. */
    uint32_t b3xde;
    /** @brief Bank 3 XHL. */
    uint32_t b3xhl;
    /** @brief Micro-DMA source address of channel 0. */
    uint32_t dmas0;
    /** @brief Micro-DMA source address of channel 1. */
    uint32_t dmas1;
    /** @brief Micro-DMA source address of channel 2. */
    uint32_t dmas2;
    /** @brief Micro-DMA source address of channel 3. */
    uint32_t dmas3;
    /** @brief Micro-DMA destination address of channel 0. */
    uint32_t dmad0;
    /** @brief Micro-DMA destination address of channel 1. */
    uint32_t dmad1;
    /** @brief Micro-DMA destination address of channel 2. */
    uint32_t dmad2;
    /** @brief Micro-DMA destination address of channel 3. */
    uint32_t dmad3;
    /** @brief Micro-DMA count and mode of channel 0. */
    uint32_t dmam0;
    /** @brief Micro-DMA count and mode of channel 1. */
    uint32_t dmam1;
    /** @brief Micro-DMA count and mode of channel 2. */
    uint32_t dmam2;
    /** @brief Micro-DMA count and mode of channel 3. */
    uint32_t dmam3;
    /** @brief The address the next interrupt entry returns to. */
    uint32_t ret;
    /** @brief Target guest address of the current indirect call or jump; read by rl_dispatch_miss. */
    uint32_t pc;
    /** @brief Interrupt nesting counter. */
    uint16_t intnest;
    /** @brief Register file pointer: the live bank, 0 to 3. */
    uint8_t rfp;
    /** @brief Interrupt mask level, 0 to 7: requests below it are held. */
    uint8_t iff;
    /** @brief Flags. */
    uint8_t f;
    /** @brief S of F'. */
    uint8_t sa;
    /** @brief Z of F'. */
    uint8_t za;
    /** @brief H of F'. */
    uint8_t ha;
    /** @brief V of F'. */
    uint8_t va;
    /** @brief N of F'. */
    uint8_t na;
    /** @brief C of F'. */
    uint8_t ca;
    /** @brief 1 while the CPU waits in HALT. */
    uint8_t halted;
    /** @brief The micro-DMA start vectors of channels 0 to 3 (DMA0V to DMA3V), 0 when off. */
    uint8_t dmav[4];
    /** @brief The level IFF takes at the sync point of the interrupt entry that runs. */
    uint8_t iff_next;
    /** @brief 1 while iff_next waits for that sync point. */
    uint8_t iff_due;
    /** @brief 1 while a repeat (LDIR, LDDR, CPIR, CPDR) goes on: its next round makes no fetch. */
    uint8_t rep;
    /** @brief The bytes in the prefetch queue, 0 to 4. */
    uint8_t piq;
    /** @brief The prefetch counter: clocks counted and not yet spent (8 bits, as ares keeps it). */
    uint8_t pic;
    /** @brief Reserved, zero. */
    uint8_t reserved0[3];
    /** @brief Pending record, valid while lifted frames return RL_PENDING. First field of the core's block (rl_ctx_common). */
    rl_pending pend;
    /** @brief Runtime thread object. */
    RL_PTR(struct rl_thread *, thread);
    /** @brief Dispatch table: one entry per guest address from disp_lo; NULL means miss. */
    RL_PTR(rl_fn *, disp_table);
    /** @brief Lowest guest code address covered by disp_table. */
    uint64_t disp_lo;
    /** @brief Number of entries in disp_table. */
    uint64_t disp_count;
    /** @brief Guest cycle clock in CPU clocks (docs/abi.md section 13). */
    rl_time time;
    /** @brief The machine's interrupt sources and bus (rl_tlcs900h_attach), or NULL. */
    RL_PTR(const rl_tlcs900h_ints *, ints);
};

_Static_assert(offsetof(rl_ctx, xwa) == 0, "xwa");
_Static_assert(offsetof(rl_ctx, xsp) == 28, "xsp");
_Static_assert(offsetof(rl_ctx, b0xwa) == 32, "b0xwa");
_Static_assert(offsetof(rl_ctx, b3xhl) == 92, "b3xhl");
_Static_assert(offsetof(rl_ctx, dmas0) == 96, "dmas0");
_Static_assert(offsetof(rl_ctx, dmad0) == 112, "dmad0");
_Static_assert(offsetof(rl_ctx, dmam0) == 128, "dmam0");
_Static_assert(offsetof(rl_ctx, ret) == 144, "ret");
_Static_assert(offsetof(rl_ctx, pc) == 148, "pc");
_Static_assert(offsetof(rl_ctx, intnest) == 152, "intnest");
_Static_assert(offsetof(rl_ctx, rfp) == 154, "rfp");
_Static_assert(offsetof(rl_ctx, iff) == 155, "iff");
_Static_assert(offsetof(rl_ctx, f) == 156, "f");
_Static_assert(offsetof(rl_ctx, ca) == 162, "ca");
_Static_assert(offsetof(rl_ctx, halted) == 163, "halted");
_Static_assert(offsetof(rl_ctx, dmav) == 164, "dmav");
_Static_assert(offsetof(rl_ctx, iff_next) == 168, "iff_next");
_Static_assert(offsetof(rl_ctx, rep) == 170, "rep");
_Static_assert(offsetof(rl_ctx, pic) == 172, "pic");
_Static_assert(offsetof(rl_ctx, pend) == 176, "pend");
_Static_assert(offsetof(rl_ctx, thread) == 200, "thread");
_Static_assert(offsetof(rl_ctx, disp_table) == 208, "disp_table");
_Static_assert(offsetof(rl_ctx, disp_lo) == 216, "disp_lo");
_Static_assert(offsetof(rl_ctx, disp_count) == 224, "disp_count");
_Static_assert(offsetof(rl_ctx, time) == 232, "time");
_Static_assert(offsetof(rl_ctx, ints) == 248, "ints");
_Static_assert(sizeof(rl_ctx) == 256, "rl_ctx size");
_Static_assert(_Alignof(rl_ctx) == 8, "rl_ctx alignment");

/** @brief Offset of the core's block (rl_ctx_common) in rl_ctx: pend to disp_count. */
#define RL_TLCS900H_COMMON_OFFSET 176u
/** @brief Offset of the rl_time clock in rl_ctx. */
#define RL_TLCS900H_TIME_OFFSET 232u
/** @brief log2 of the dispatch granule: TLCS-900/H instructions are byte aligned. */
#define RL_TLCS900H_CODE_SHIFT 0u

_Static_assert(offsetof(rl_ctx, pend) == RL_TLCS900H_COMMON_OFFSET + offsetof(rl_ctx_common, pend), "common pend");
_Static_assert(offsetof(rl_ctx, thread) == RL_TLCS900H_COMMON_OFFSET + offsetof(rl_ctx_common, thread), "common thread");
_Static_assert(offsetof(rl_ctx, disp_table) == RL_TLCS900H_COMMON_OFFSET + offsetof(rl_ctx_common, disp_table), "common disp_table");
_Static_assert(offsetof(rl_ctx, disp_lo) == RL_TLCS900H_COMMON_OFFSET + offsetof(rl_ctx_common, disp_lo), "common disp_lo");
_Static_assert(offsetof(rl_ctx, disp_count) == RL_TLCS900H_COMMON_OFFSET + offsetof(rl_ctx_common, disp_count), "common disp_count");
_Static_assert(sizeof(rl_ctx_common) == offsetof(rl_ctx, time) - RL_TLCS900H_COMMON_OFFSET, "common block size");
_Static_assert(offsetof(rl_ctx, time) == RL_TLCS900H_TIME_OFFSET, "time offset");

/** @brief Guest memory accessors the lifted code uses: the 16 MiB bus is host memory at mem, little endian. */
#include <relift/memory_le.h>

/** @brief Dispatch miss handler. Reads the target from c->pc. Has the lifted signature so a miss is a call in place. */
RL_RUNTIME_API uint64_t rl_dispatch_miss(rl_ctx *c, uint8_t *mem);

/** @brief Looks up the host function for guest address target; NULL on a miss. */
static inline rl_fn rl_find(const rl_ctx *c, uint64_t target)
{
    uint64_t i = target - c->disp_lo;
    rl_fn f = 0;
    if (i < c->disp_count) {
#if defined(RL_HOTLOAD)
        f = __atomic_load_n(&c->disp_table[i], __ATOMIC_ACQUIRE);
#else
        f = c->disp_table[i];
#endif
    }
    return f;
}

/** @brief Looks up the host function for guest address target; returns rl_dispatch_miss on a miss. */
static inline rl_fn rl_lookup(const rl_ctx *c, uint64_t target)
{
    rl_fn f = rl_find(c, target);
    return f ? f : rl_dispatch_miss;
}

/** @brief Indirect call: records the target for the miss handler and returns the function to call. */
static inline rl_fn rl_indirect(rl_ctx *c, uint64_t target)
{
    c->pc = (uint32_t)target;
    return rl_lookup(c, target);
}

/** @brief The lookup of RL_JUMP: records the target and returns its function, or NULL on a miss. */
static inline rl_fn rl_jump_find(rl_ctx *c, uint64_t target)
{
    c->pc = (uint32_t)target;
    return rl_find(c, target);
}

/**
 * @brief The miss path of RL_JUMP: the target is in c->pc and the guest
 * address of the transferring instruction in c->pend.pc. Has the lifted
 * signature so the miss stays a tail call.
 */
RL_RUNTIME_API uint64_t rl_dispatch_jump_miss(rl_ctx *c, uint8_t *mem);

/**
 * @brief The guest executes an instruction the lifter cannot lift: reports it
 * with the registers and stops the guest. insn is the instruction bytes, first
 * byte most significant. Returns RL_PENDING.
 */
RL_RUNTIME_API int rl_undefined(rl_ctx *c, uint8_t *mem, uint64_t pc, uint32_t insn);
/** @brief A trap the lifter placed for an operation with no lifted meaning: reports it and stops the guest. Returns RL_PENDING. */
RL_RUNTIME_API int rl_trap(rl_ctx *c, uint8_t *mem, uint32_t code);

/**
 * @brief The level an instruction (EI, POP SR, RETI) gives
 * IFF, called just before the sync point that follows it. Requests at or above
 * the level are taken from then on: when one waits, the budget ends so the sync
 * point takes it.
 */
RL_RUNTIME_API void rl_tlcs900h_iff(rl_ctx *c, uint8_t iff);
/**
 * @brief HALT, after the lifter charged its clocks: the CPU waits until a
 * request can be taken (an interrupt at or above IFF, NMI, or a micro-DMA
 * start), advancing the clock through the scheduler in steps of 16 clocks.
 * The request is taken at the sync point that ends the HALT block, with the
 * address after HALT as the return address; a micro-DMA transfer ends the
 * HALT too. A HALT that nothing can end stops the guest with a report.
 */
RL_RUNTIME_API void rl_tlcs900h_wait(rl_ctx *c, uint8_t *mem);

/** @brief The machine's bus speed table, or NULL. */
static inline const uint8_t *rl_tlcs900h_speed(const rl_ctx *c) { return c->ints ? c->ints->speed : 0; }

/** @brief The bus cycles of a data access of size bytes at addr on a page of speed e. */
static inline unsigned rl_tlcs900h_cycles(unsigned e, uint32_t addr, unsigned size)
{
    if (!(e & RL_TLCS900H_BUS_WORD))
        return size;
    if (size == 1u)
        return 1u;
    return (size == 2u ? 1u : 2u) + (addr & 1u);
}

/** @brief The queue reads ahead from at plus its length while the counter covers a read and it holds under 3 bytes. */
static inline void rl_tlcs900h_fill(rl_ctx *c, int64_t *budget, const uint8_t *s, uint32_t at)
{
    while (c->pic && c->piq < 3u) {
        uint32_t a = (at + c->piq) & RL_TLCS900H_ADDR_MASK;
        unsigned e = s[a >> 8];
        unsigned k = e & 0x7Fu;
        unsigned word = (e & RL_TLCS900H_BUS_WORD) != 0;
        unsigned need = word && (a & 1u) ? 2u * k : k;
        if (need > c->pic)
            break;
        c->pic = (uint8_t)(c->pic - need);
        *budget -= (int64_t)k;
        c->piq = (uint8_t)(c->piq + (word && !(a & 1u) ? 2u : 1u));
    }
}

/** @brief n clocks counted when cond is 1, at the next instruction byte at. */
static inline void rl_tlcs900h_spend(rl_ctx *c, int64_t *budget, unsigned cond, unsigned n, uint32_t at)
{
    const uint8_t *s = rl_tlcs900h_speed(c);
    if (!cond)
        return;
    if (!s) {
        *budget -= (int64_t)n;
        return;
    }
    c->pic = (uint8_t)(c->pic + n);
    rl_tlcs900h_fill(c, budget, s, at);
}

/** @brief The instruction takes its byte at at from the queue, reading it when the queue is empty; nothing when skip is 1. */
static inline void rl_tlcs900h_fetch(rl_ctx *c, int64_t *budget, unsigned skip, uint32_t at)
{
    const uint8_t *s = rl_tlcs900h_speed(c);
    if (skip || !s)
        return;
    rl_tlcs900h_fill(c, budget, s, at);
    if (!c->piq) {
        at &= RL_TLCS900H_ADDR_MASK;
        unsigned e = s[at >> 8];
        *budget -= (int64_t)(e & 0x7Fu);
        c->piq = (uint8_t)((e & RL_TLCS900H_BUS_WORD) && !(at & 1u) ? 2u : 1u);
    }
    c->piq--;
}

/** @brief Before an operand access: the counted clocks are spent. */
static inline void rl_tlcs900h_flush(rl_ctx *c, int64_t *budget)
{
    *budget -= (int64_t)c->pic;
    c->pic = 0;
}

/** @brief The wait of a data access of size bytes at addr: its first bus cycle (phase 0, before it) or the rest (phase 1). */
static inline void rl_tlcs900h_access(rl_ctx *c, int64_t *budget, uint32_t addr, unsigned size, unsigned phase)
{
    const uint8_t *s = rl_tlcs900h_speed(c);
    if (!s)
        return;
    addr &= RL_TLCS900H_ADDR_MASK;
    unsigned e = s[addr >> 8];
    unsigned n = phase ? rl_tlcs900h_cycles(e, addr, size) - 1u : 1u;
    *budget -= (int64_t)(n * (e & 0x7Fu));
}

/** @brief A control transfer when cond is 1: the counted clocks are spent and the queue emptied. */
static inline void rl_tlcs900h_invalidate(rl_ctx *c, int64_t *budget, unsigned cond)
{
    if (!cond)
        return;
    *budget -= (int64_t)c->pic;
    c->pic = 0;
    c->piq = 0;
}

#endif

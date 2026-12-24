/**
 * @file relift/spu/abi.h
 * @brief Runtime ABI contract between relift-emitted C for SPU guest code
 * and the relift C runtime: the register context, the channel numbers and
 * the entries lifted code calls. The register slots follow relift-cpu-spu's
 * register file (cpus/spu/src/regs.rs): r0 to r127, SRR0, FPSCR. Any change
 * to a type, layout, signature or constant here bumps RL_ABI_VERSION.
 *
 * Lifted functions have the core's signature: the context and the local
 * store base as mem. Local store addresses are masked by the lifted code,
 * so no bounds check is emitted. Quadwords are 128-bit values with word 0
 * in the top bits; the emitter swaps every access around host-order copies.
 *
 * Intrinsics (relift-cpu-spu names to C calls):
 *   spu.rdch(ca)               rl_spu_rdch(c, ca)
 *   spu.wrch(ca, v)            rl_spu_wrch(c, ca, v)
 *   spu.rchcnt(ca)             rl_spu_rchcnt(c, ca)
 *   spu.ext_cond()             rl_spu_ext_cond(c)
 *   spu.set_interrupts(t, e)   rl_spu_set_interrupts(c, t, e)
 *   spu.pure_fext(op,a,b,c,i)  rl_spu_fext(op, a, b, c, i)
 *   spu.pure_fdbl(op,a,b,c,rn) rl_spu_fdbl(op, a, b, c, rn)
 */
#ifndef RELIFT_SPU_ABI_H
#define RELIFT_SPU_ABI_H

#include <relift/abi_core.h>

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <stdatomic.h>

/** @brief Local store size of a PS3 SPU. */
#define RL_SPU_LS_SIZE 0x40000u
/** @brief Local store limit mask (LSLR). */
#define RL_SPU_LSLR 0x3FFFFu
/** @brief log2 of the dispatch granule: SPU instructions are 4-byte words. */
#define RL_SPU_CODE_SHIFT 2u

/** @brief The trap code of stop and stopd: STOP | signal (relift-cpu-spu STOP). */
#define RL_SPU_TRAP_STOP 0x10000u
/** @brief The guard code of a halt whose condition holds (relift-cpu-spu HALT). */
#define RL_SPU_TRAP_HALT 0x300u
/** @brief The guard code of a floating-point result no source gives (FP_UNKNOWN). */
#define RL_SPU_TRAP_FP_UNKNOWN 0x400u
/** @brief The guard code of an instruction the PS3's Cell does not have (INVALID). */
#define RL_SPU_TRAP_INVALID 0x500u

/** @brief The channels (CBEA numbers). */
enum rl_spu_channel {
    RL_SPU_RD_EVENT_STAT = 0,
    RL_SPU_WR_EVENT_MASK = 1,
    RL_SPU_WR_EVENT_ACK = 2,
    RL_SPU_RD_SIG_NOTIFY1 = 3,
    RL_SPU_RD_SIG_NOTIFY2 = 4,
    RL_SPU_WR_DEC = 7,
    RL_SPU_RD_DEC = 8,
    RL_MFC_WR_MS_SYNC_REQ = 9,
    RL_SPU_RD_EVENT_MASK = 11,
    RL_MFC_RD_TAG_MASK = 12,
    RL_SPU_RD_MACH_STAT = 13,
    RL_SPU_WR_SRR0 = 14,
    RL_SPU_RD_SRR0 = 15,
    RL_MFC_LSA = 16,
    RL_MFC_EAH = 17,
    RL_MFC_EAL = 18,
    RL_MFC_SIZE = 19,
    RL_MFC_TAG_ID = 20,
    RL_MFC_CMD = 21,
    RL_MFC_WR_TAG_MASK = 22,
    RL_MFC_WR_TAG_UPDATE = 23,
    RL_MFC_RD_TAG_STAT = 24,
    RL_MFC_RD_LIST_STALL_STAT = 25,
    RL_MFC_WR_LIST_STALL_ACK = 26,
    RL_MFC_RD_ATOMIC_STAT = 27,
    RL_SPU_WR_OUT_MBOX = 28,
    RL_SPU_RD_IN_MBOX = 29,
    RL_SPU_WR_OUT_INTR_MBOX = 30
};

/** @brief The list bit of an MFC opcode (getl, putl and their b and f forms). */
#define RL_MFC_LIST 0x04u

/** @brief MFC command opcodes (the low 16 bits of an MFC_Cmd write; bits 16 to 23 are the replacement class, 24 to 31 the transfer class). */
enum rl_mfc_op {
    RL_MFC_PUT = 0x20, RL_MFC_PUTB = 0x21, RL_MFC_PUTF = 0x22, RL_MFC_PUTS = 0x28, RL_MFC_PUTR = 0x30,
    RL_MFC_PUTL = 0x24, RL_MFC_PUTLB = 0x25, RL_MFC_PUTLF = 0x26,
    RL_MFC_GET = 0x40, RL_MFC_GETB = 0x41, RL_MFC_GETF = 0x42, RL_MFC_GETS = 0x48,
    RL_MFC_GETL = 0x44, RL_MFC_GETLB = 0x45, RL_MFC_GETLF = 0x46,
    RL_MFC_SNDSIG = 0xA0, RL_MFC_SNDSIGB = 0xA1, RL_MFC_SNDSIGF = 0xA2,
    RL_MFC_PUTLLUC = 0xB0, RL_MFC_PUTLLC = 0xB4, RL_MFC_PUTQLLUC = 0xB8,
    RL_MFC_BARRIER = 0xC0, RL_MFC_EIEIO = 0xC8, RL_MFC_SYNC = 0xCC, RL_MFC_GETLLAR = 0xD0
};

/** @brief SPU event bits (SPU_RdEventStat, SPU_WrEventMask, SPU_WrEventAck). */
enum rl_spu_event {
    RL_SPU_EVENT_TAG_UPDATE = 0x0001,
    RL_SPU_EVENT_LIST_STALL = 0x0002,
    RL_SPU_EVENT_QUEUE_AVAILABLE = 0x0008,
    RL_SPU_EVENT_IN_MBOX = 0x0010,
    RL_SPU_EVENT_DEC = 0x0020,
    RL_SPU_EVENT_OUT_INTR_MBOX = 0x0040,
    RL_SPU_EVENT_OUT_MBOX = 0x0080,
    RL_SPU_EVENT_SIGNAL2 = 0x0100,
    RL_SPU_EVENT_SIGNAL1 = 0x0200,
    RL_SPU_EVENT_LLR_LOST = 0x0400
};

/** @brief MFC_RdAtomicStat values. */
enum rl_mfc_atomic_stat {
    RL_MFC_PUTLLC_FAILED = 1, RL_MFC_PUTLLUC_DONE = 2, RL_MFC_GETLLAR_DONE = 4
};

struct rl_spu_ops;

/** @brief The stalled-list state of one MFC tag. */
typedef struct rl_spu_stall {
    /** @brief 1 while a list waits on MFC_WrListStallAck. */
    uint32_t on;
    /** @brief 1 when the list gets (0: puts). */
    uint32_t get;
    /** @brief The next list element's local store address. */
    uint32_t list;
    /** @brief The bytes of list left. */
    uint32_t left;
    /** @brief The next transfer's local store address. */
    uint32_t lsa;
    /** @brief The effective address high word of the list's transfers. */
    uint32_t eah;
} rl_spu_stall;

/** @brief The runtime's channel, MFC, mailbox, signal and event state of one SPU (spu.h documents its use). */
typedef struct rl_spu_chan {
    /** @brief The guest layer's hooks, NULL for the defaults. */
    const struct rl_spu_ops *ops;
    /** @brief Passed to the hooks. */
    void *user;
    /** @brief Main storage of the default effective address mapping. */
    uint8_t *main_mem;
    /** @brief Bytes of main_mem. */
    uint64_t main_size;
    /** @brief The default clock, in decrementer ticks. */
    uint64_t ticks;
    /** @brief The clock when the decrementer was loaded. */
    uint64_t dec_at;
    /** @brief The decrementer's loaded value. */
    uint32_t dec_base;
    /** @brief 1 while the decrementer runs. */
    uint32_t dec_on;
    /** @brief MFC_LSA. */
    uint32_t lsa;
    /** @brief MFC_EAH. */
    uint32_t eah;
    /** @brief MFC_EAL. */
    uint32_t eal;
    /** @brief MFC_Size. */
    uint32_t size;
    /** @brief MFC_TagID (0 to 31). */
    uint32_t tag;
    /** @brief The class bits of the last MFC_Cmd (command >> 16). */
    uint32_t class_id;
    /** @brief MFC_WrTagMask. */
    uint32_t tag_mask;
    /** @brief The pending tag status update: 0 none, else 1 immediate, 2 any, 3 all, plus one. */
    uint32_t tag_update;
    /** @brief Tags with a transfer not complete (a stalled list). */
    uint32_t tag_pending;
    /** @brief Tags whose list stalled, MFC_RdListStallStat. */
    uint32_t stall_report;
    /** @brief The per tag stalled lists. */
    rl_spu_stall stall[32];
    /** @brief The inbound mailbox, four deep. */
    uint32_t in_mbox[4];
    /** @brief Entries in the inbound mailbox. */
    uint32_t in_count;
    /** @brief The outbound mailbox. */
    uint32_t out_mbox;
    /** @brief 1 when the outbound mailbox holds a value. */
    uint32_t out_full;
    /** @brief The outbound interrupt mailbox. */
    uint32_t out_intr_mbox;
    /** @brief 1 when the outbound interrupt mailbox holds a value. */
    uint32_t out_intr_full;
    /** @brief Signal notification registers 1 and 2. */
    uint32_t sig[2];
    /** @brief 1 when a signal register holds a value not yet read. */
    uint32_t sig_valid[2];
    /** @brief 1 when a signal register ORs writes (otherwise a write replaces). */
    uint32_t sig_or[2];
    /** @brief SPU_WrEventMask. */
    uint32_t event_mask;
    /** @brief Latched event bits (tag update, list stall, decrementer, lost reservation). */
    uint32_t event_latch;
    /** @brief The value MFC_RdAtomicStat gives. */
    uint32_t atomic_stat;
    /** @brief 1 while an atomic status waits to be read. */
    uint32_t atomic_valid;
    /** @brief 1 while the getllar reservation is held. */
    uint32_t resv_held;
    /** @brief 1 while interrupts are enabled (spu.set_interrupts). */
    uint32_t int_enable;
    /** @brief The reserved line's effective address. */
    uint64_t resv_line;
    /** @brief The line's version at the getllar. */
    uint64_t resv_ver;
    /** @brief The channel (plus one) the last blocking access gave up on, 0 when it completed. */
    uint32_t blocked;
    /** @brief DMA commands refused (bad size, alignment, address or command). */
    uint32_t dma_faults;
    /** @brief Spin lock over the mailboxes, signals and event latches (PPE side and SPU side). */
    char lock;
} rl_spu_chan;

/**
 * @brief Guest thread context: one SPU. r is the 128 registers, srr0 the
 * interrupt return address, fpscr the floating-point status; ch is the
 * runtime's channel state.
 */
struct rl_ctx {
    /** @brief The registers r0 to r127. */
    rl_u128 r[128];
    /** @brief The interrupt return address. */
    uint32_t srr0;
    /** @brief Reserved, zero. */
    uint32_t reserved0[3];
    /** @brief The floating-point status and control register. */
    rl_u128 fpscr;
    /** @brief The local store (RL_SPU_LS_SIZE bytes), also lifted code's mem. */
    RL_PTR(uint8_t *, ls);
    /** @brief The guest address at a trap. */
    uint64_t pc;
    /** @brief The channel and MFC state. */
    rl_spu_chan ch;
    /** @brief Pending record, valid while lifted frames return RL_PENDING. First field of the core's block (rl_ctx_common). */
    rl_pending pend;
    /** @brief Runtime thread object. */
    RL_PTR(struct rl_thread *, thread);
    /** @brief Dispatch table: one entry per word from disp_lo; NULL means miss. */
    RL_PTR(rl_fn *, disp_table);
    /** @brief Lowest guest code address covered by disp_table. */
    uint64_t disp_lo;
    /** @brief Number of entries in disp_table. */
    uint64_t disp_count;
    /** @brief Preemption clock. */
    rl_time time;
} __attribute__((aligned(16)));

/** @brief The context under the name the SPU layer's host API uses. */
typedef struct rl_ctx rl_spu_ctx;

_Static_assert(offsetof(rl_ctx, r) == 0, "r");
_Static_assert(offsetof(rl_ctx, srr0) == 2048, "srr0");
_Static_assert(offsetof(rl_ctx, fpscr) == 2064, "fpscr");
_Static_assert(offsetof(rl_ctx, ls) == 2080, "ls");
_Static_assert(offsetof(rl_ctx, pend) % 8 == 0, "common alignment");

/** @brief Offset of the core's block (rl_ctx_common) in rl_ctx: pend to disp_count. */
#define RL_SPU_COMMON_OFFSET offsetof(struct rl_ctx, pend)

_Static_assert(offsetof(rl_ctx, pend) == RL_SPU_COMMON_OFFSET + offsetof(rl_ctx_common, pend), "common pend");
_Static_assert(offsetof(rl_ctx, disp_count) == RL_SPU_COMMON_OFFSET + offsetof(rl_ctx_common, disp_count), "common disp_count");
_Static_assert(sizeof(rl_ctx_common) == offsetof(rl_ctx, time) - RL_SPU_COMMON_OFFSET, "common block size");

/** @brief spu.rdch: reads channel ca into the preferred slot (word 0); waits through the guest layer's hook, or gives 0 with rl_ctx.blocked set. */
RL_RUNTIME_API rl_u128 rl_spu_rdch(rl_ctx *c, unsigned ca);
/** @brief spu.wrch: writes the preferred slot of v to channel ca. */
RL_RUNTIME_API void rl_spu_wrch(rl_ctx *c, unsigned ca, rl_u128 v);
/** @brief spu.rchcnt: the count of channel ca. */
RL_RUNTIME_API uint32_t rl_spu_rchcnt(rl_ctx *c, unsigned ca);
/** @brief spu.ext_cond: 1 when an unmasked SPU event is pending. */
RL_RUNTIME_API uint32_t rl_spu_ext_cond(rl_ctx *c);
/** @brief spu.set_interrupts: when taken is 1, sets interrupt enable to enable. */
RL_RUNTIME_API void rl_spu_set_interrupts(rl_ctx *c, unsigned taken, unsigned enable);

/** @brief spu.pure_fext (cpus/spu/src/fpcore.rs eval): the result in bits 31 to 0, DIFF, UNF, OVF, DBZ in bits 32 to 35. */
RL_RUNTIME_API rl_u128 rl_spu_fext(unsigned op, uint32_t a, uint32_t b, uint32_t c, unsigned i8);
/** @brief spu.pure_fdbl (fpcore.rs eval_double): the result doubleword in bits 63 to 0, DENORM, NAN, INV, INX, UNF, OVF in bits 64 to 69. */
RL_RUNTIME_API rl_u128 rl_spu_fdbl(unsigned op, uint64_t a, uint64_t b, uint64_t c, unsigned rn);

/** @brief Local store accessors: host order (the emitter swaps), addresses already masked by the lifted code. */
static inline uint8_t rl_ld8(const uint8_t *mem, uint64_t a) { return mem[a]; }
/** @brief A 16-bit load. */
static inline uint16_t rl_ld16(const uint8_t *mem, uint64_t a) { uint16_t v; memcpy(&v, mem + a, 2); return v; }
/** @brief A 32-bit load. */
static inline uint32_t rl_ld32(const uint8_t *mem, uint64_t a) { uint32_t v; memcpy(&v, mem + a, 4); return v; }
/** @brief A 64-bit load. */
static inline uint64_t rl_ld64(const uint8_t *mem, uint64_t a) { uint64_t v; memcpy(&v, mem + a, 8); return v; }
/** @brief A 128-bit load. */
static inline rl_u128 rl_ld128(const uint8_t *mem, uint64_t a) { rl_u128 v; memcpy(&v, mem + a, 16); return v; }
/** @brief An 8-bit store. */
static inline void rl_st8(uint8_t *mem, uint64_t a, uint8_t v) { mem[a] = v; }
/** @brief A 16-bit store. */
static inline void rl_st16(uint8_t *mem, uint64_t a, uint16_t v) { memcpy(mem + a, &v, 2); }
/** @brief A 32-bit store. */
static inline void rl_st32(uint8_t *mem, uint64_t a, uint32_t v) { memcpy(mem + a, &v, 4); }
/** @brief A 64-bit store. */
static inline void rl_st64(uint8_t *mem, uint64_t a, uint64_t v) { memcpy(mem + a, &v, 8); }
/** @brief A 128-bit store. */
static inline void rl_st128(uint8_t *mem, uint64_t a, rl_u128 v) { memcpy(mem + a, &v, 16); }
/** @brief sync and dsync: a sequentially consistent fence. */
static inline void rl_dmb_full(void) { __atomic_thread_fence(__ATOMIC_SEQ_CST); }

/**
 * @brief The SPU layer's dispatch misses. The names lifted code uses are
 * mapped to these so an SPU layer links into one program with another CPU
 * layer (the PPE's), each with its own miss paths.
 */
RL_RUNTIME_API uint64_t rl_spu_dispatch_miss(rl_ctx *c, uint8_t *mem);
/** @brief The miss of RL_JUMP and RL_CALL: the site in c->pend.pc, the target in c->pc. */
RL_RUNTIME_API uint64_t rl_spu_dispatch_jump_miss(rl_ctx *c, uint8_t *mem);
#define rl_dispatch_miss rl_spu_dispatch_miss
#define rl_dispatch_jump_miss rl_spu_dispatch_jump_miss

/** @brief The host function for local store address target, NULL on a miss. */
static inline rl_fn rl_find(const rl_ctx *c, uint64_t target)
{
    uint64_t i = (target - c->disp_lo) >> RL_SPU_CODE_SHIFT;
    if (RL_UNLIKELY(i >= c->disp_count || (target & 3u)))
        return 0;
    return c->disp_table[i];
}

/** @brief The host function for target; rl_spu_dispatch_miss on a miss. */
static inline rl_fn rl_lookup(const rl_ctx *c, uint64_t target)
{
    rl_fn f = rl_find(c, target);
    return RL_UNLIKELY(!f) ? rl_spu_dispatch_miss : f;
}

/** @brief Indirect call: records the target for the miss path and gives the function to call. */
static inline rl_fn rl_indirect(rl_ctx *c, uint64_t target)
{
    c->pc = target;
    return rl_lookup(c, target);
}

/** @brief The lookup of RL_JUMP: records the target and gives its function, or NULL on a miss. */
static inline rl_fn rl_jump_find(rl_ctx *c, uint64_t target)
{
    c->pc = target;
    return rl_find(c, target);
}

/** @brief stop and stopd (code RL_SPU_TRAP_STOP | signal), the SPU stopped after the instruction: through the trap hook of rl_spu_ops. */
RL_RUNTIME_API int rl_spu_trap(rl_ctx *c, uint8_t *mem, uint32_t code);
/** @brief A guard whose condition holds (RL_SPU_TRAP_HALT, _FP_UNKNOWN, _INVALID) at pc with instruction word insn. */
RL_RUNTIME_API int rl_spu_guard_trap(rl_ctx *c, uint8_t *mem, uint32_t code, uint64_t pc, uint64_t insn);
/** @brief An instruction that did not lift, reached: stops with a report. */
RL_RUNTIME_API int rl_spu_undefined(rl_ctx *c, uint8_t *mem, uint64_t pc, uint64_t insn);

#endif

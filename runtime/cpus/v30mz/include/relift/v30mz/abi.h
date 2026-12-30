/**
 * @file relift/v30mz/abi.h
 * @brief Runtime ABI contract between relift-emitted C for NEC V30MZ guest
 * code and the relift C runtime: the register context, the guest cycle clock,
 * dispatch and the entries lifted code calls (cpus/x86/v30mz/src/frontend.rs).
 *
 * Every lifted translation unit for a V30MZ guest includes this header; it
 * includes relift/abi_core.h, the CPU-neutral half. Any change to a type,
 * layout, signature or constant here bumps RL_ABI_VERSION.
 *
 * A block address is CS:IP as CS << 16 | IP. Two synthetic ranges sit above
 * it (cpus/x86/v30mz/src/lift): the address plus RL_V30MZ_HALF is the taken
 * half of an instruction that is two blocks, and RL_V30MZ_ENTRY plus n is
 * interrupt entry n, which reads the IP it returns to from ret (with CS
 * still the interrupted code segment), pushes PSW, CS and ret and goes
 * through the vector table at 0:4n. Memory accesses are bytes at the 20-bit
 * address; ports are at RL_V30MZ_PORTS plus the port. Before each byte the
 * lifted code calls rl_v30mz_bus or rl_v30mz_port, which charge the clocks
 * of the bus there.
 */
#ifndef RELIFT_V30MZ_ABI_H
#define RELIFT_V30MZ_ABI_H

#include <relift/abi_core.h>

/** @brief The entries lifted code calls by their plain names are this CPU layer's own symbols, so layers of
 * several CPU families link into one program. */
#define rl_dispatch_miss rl_v30mz_dispatch_miss
#define rl_dispatch_jump_miss rl_v30mz_dispatch_jump_miss
#define rl_undefined rl_v30mz_undefined
#define rl_trap rl_v30mz_trap

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/** @brief Added to the address of an instruction that is two blocks: the block of its taken case. */
#define RL_V30MZ_HALF (UINT64_C(1) << 32)
/** @brief The address of the interrupt entry blocks: this plus the vector. */
#define RL_V30MZ_ENTRY (UINT64_C(2) << 32)
/** @brief The number of interrupt entries. */
#define RL_V30MZ_ENTRIES 256u
/** @brief The address of port 0 in the space of the lifted code's I/O accesses, above the 1 MiB of memory. */
#define RL_V30MZ_PORTS 0x100000u
/** @brief The 20-bit address mask of the bus. */
#define RL_V30MZ_ADDR_MASK 0xFFFFFu

/** @brief PSW bits as the lifted code keeps them in rl_ctx.psw (the PSW's own positions). */
#define RL_V30MZ_PSW_CY 0x0001u
#define RL_V30MZ_PSW_P 0x0004u
#define RL_V30MZ_PSW_AC 0x0010u
#define RL_V30MZ_PSW_Z 0x0040u
#define RL_V30MZ_PSW_S 0x0080u
#define RL_V30MZ_PSW_BRK 0x0100u
#define RL_V30MZ_PSW_IE 0x0200u
#define RL_V30MZ_PSW_DIR 0x0400u
#define RL_V30MZ_PSW_V 0x0800u
#define RL_V30MZ_PSW_MD 0x8000u

/** @brief rl_ctx.mem_speed and io_speed entries: the clocks of one bus cycle in the low 7 bits, this bit for a 16-bit bus. */
#define RL_V30MZ_BUS_WORD 0x80u

struct rl_v30mz_ints;

/**
 * @brief Guest thread context. One per guest thread, allocated by the
 * runtime.
 *
 * ax to di are the word registers (AW CW DW BW SP BP IX IY), es to ds the
 * segment registers (DS1 PS SS DS0), psw the flags at their PSW bit
 * positions (the bits the CPU fixes, 1 and 12 to 14, read as 0 here), rep 1
 * while a repeated string instruction goes on, ret the IP the next
 * interrupt entry returns to. pc is the block address of the current
 * indirect transfer. mem_speed holds the bus of each 64 KiB region of the
 * 20-bit space and io_speed that of ports 0x00-0xBF and 0x100 up (0) and of
 * ports 0xC0-0xFF (1), as the guest layer sets them.
 */
struct rl_ctx {
    /** @brief AW. */
    uint16_t ax;
    /** @brief CW. */
    uint16_t cx;
    /** @brief DW. */
    uint16_t dx;
    /** @brief BW. */
    uint16_t bx;
    /** @brief SP. */
    uint16_t sp;
    /** @brief BP. */
    uint16_t bp;
    /** @brief IX. */
    uint16_t si;
    /** @brief IY. */
    uint16_t di;
    /** @brief DS1. */
    uint16_t es;
    /** @brief PS. */
    uint16_t cs;
    /** @brief SS. */
    uint16_t ss;
    /** @brief DS0. */
    uint16_t ds;
    /** @brief The PSW flags (RL_V30MZ_PSW_*). */
    uint16_t psw;
    /** @brief The IP the next interrupt entry returns to. */
    uint16_t ret;
    /** @brief 1 while a repeated string instruction goes on: its next round charges no prefix clocks. */
    uint8_t rep;
    /** @brief 1 while the CPU waits in HLT. */
    uint8_t halted;
    /** @brief Reserved, zero. */
    uint8_t reserved0[2];
    /** @brief Block address of the current indirect transfer; read by rl_dispatch_miss. */
    uint32_t pc;
    /** @brief The bus of each 64 KiB region: clocks per cycle, RL_V30MZ_BUS_WORD for a 16-bit bus. */
    uint8_t mem_speed[16];
    /** @brief The bus of the ports: [0] every port but 0xC0-0xFF, [1] those. */
    uint8_t io_speed[2];
    /** @brief Reserved, zero. */
    uint8_t reserved1[6];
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
    /** @brief The machine's interrupt controller (rl_v30mz_attach), or NULL. */
    RL_PTR(const struct rl_v30mz_ints *, ints);
};

_Static_assert(offsetof(rl_ctx, ax) == 0, "ax");
_Static_assert(offsetof(rl_ctx, es) == 16, "es");
_Static_assert(offsetof(rl_ctx, psw) == 24, "psw");
_Static_assert(offsetof(rl_ctx, ret) == 26, "ret");
_Static_assert(offsetof(rl_ctx, rep) == 28, "rep");
_Static_assert(offsetof(rl_ctx, pc) == 32, "pc");
_Static_assert(offsetof(rl_ctx, mem_speed) == 36, "mem_speed");
_Static_assert(offsetof(rl_ctx, io_speed) == 52, "io_speed");
_Static_assert(offsetof(rl_ctx, pend) == 64, "pend");
_Static_assert(offsetof(rl_ctx, time) == 120, "time");
_Static_assert(offsetof(rl_ctx, ints) == 136, "ints");
_Static_assert(sizeof(rl_ctx) == 144, "rl_ctx size");
_Static_assert(_Alignof(rl_ctx) == 8, "rl_ctx alignment");

/** @brief Offset of the core's block (rl_ctx_common) in rl_ctx: pend to disp_count. */
#define RL_V30MZ_COMMON_OFFSET 64u
/** @brief Offset of the rl_time clock in rl_ctx. */
#define RL_V30MZ_TIME_OFFSET 120u
/** @brief log2 of the dispatch granule: V30MZ instructions are byte aligned. */
#define RL_V30MZ_CODE_SHIFT 0u

_Static_assert(offsetof(rl_ctx, pend) == RL_V30MZ_COMMON_OFFSET + offsetof(rl_ctx_common, pend), "common pend");
_Static_assert(offsetof(rl_ctx, thread) == RL_V30MZ_COMMON_OFFSET + offsetof(rl_ctx_common, thread), "common thread");
_Static_assert(offsetof(rl_ctx, disp_table) == RL_V30MZ_COMMON_OFFSET + offsetof(rl_ctx_common, disp_table), "common disp_table");
_Static_assert(offsetof(rl_ctx, disp_lo) == RL_V30MZ_COMMON_OFFSET + offsetof(rl_ctx_common, disp_lo), "common disp_lo");
_Static_assert(offsetof(rl_ctx, disp_count) == RL_V30MZ_COMMON_OFFSET + offsetof(rl_ctx_common, disp_count), "common disp_count");
_Static_assert(sizeof(rl_ctx_common) == offsetof(rl_ctx, time) - RL_V30MZ_COMMON_OFFSET, "common block size");
_Static_assert(offsetof(rl_ctx, time) == RL_V30MZ_TIME_OFFSET, "time offset");

/** @brief Guest memory accessors the lifted code uses: the 1 MiB bus is host memory at mem, little endian. */
#include <relift/memory_le.h>

/** @brief Dispatch miss handler. Reads the target from c->pc. Has the lifted signature so a miss is a call in place. */
RL_RUNTIME_API uint64_t rl_dispatch_miss(rl_ctx *c, uint8_t *mem);

/** @brief Looks up the host function for guest address target in the flat table; NULL on a miss. */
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
 * with the registers and stops the guest. Returns RL_PENDING.
 */
RL_RUNTIME_API int rl_undefined(rl_ctx *c, uint8_t *mem, uint64_t pc, uint32_t insn);
/** @brief A trap the lifter placed for an operation with no lifted meaning: reports it and stops the guest. Returns RL_PENDING. */
RL_RUNTIME_API int rl_trap(rl_ctx *c, uint8_t *mem, uint32_t code);

/**
 * @brief HLT, after the lifter charged its clocks: the CPU waits until the
 * machine has an interrupt request, advancing the clock through the
 * scheduler. A request ends the wait whether IE is set or not, as on the
 * V30MZ; it is taken at the sync point that ends the HLT block when IE is
 * set. A HLT that nothing can end stops the guest with a report.
 */
RL_RUNTIME_API void rl_v30mz_wait(rl_ctx *c, uint8_t *mem);

/**
 * @brief The clocks of one memory byte access at the 20-bit addr, before it:
 * the speed of the region, and for a word's second byte (second 1) only when
 * the bus there is 8 bits wide or the byte's address is even.
 */
static inline void rl_v30mz_bus(rl_ctx *c, int64_t *budget, uint32_t addr, unsigned second)
{
    unsigned e = c->mem_speed[(addr >> 16) & 15u];
    if (!second || !(e & RL_V30MZ_BUS_WORD) || !(addr & 1u))
        *budget -= (int64_t)(e & 0x7Fu);
}

/** @brief The same for a port access at RL_V30MZ_PORTS plus the port, by the port's width and speed. */
static inline void rl_v30mz_port(rl_ctx *c, int64_t *budget, uint32_t addr, unsigned second)
{
    uint32_t port = (addr - RL_V30MZ_PORTS) & 0xFFFFu;
    unsigned e = c->io_speed[port >= 0xC0u && port <= 0xFFu];
    if (!second || !(e & RL_V30MZ_BUS_WORD) || !(port & 1u))
        *budget -= (int64_t)(e & 0x7Fu);
}

#endif

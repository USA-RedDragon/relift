/**
 * @file ps2_int.h
 * @brief The machine's state shared by the bus (ps2.c) and the kernel
 * (kernel.c).
 */
#ifndef RELIFT_PS2_INT_H
#define RELIFT_PS2_INT_H

#include "ps2.h"

/** @brief Handlers a kernel table holds per cause or channel. */
#define RL_EE_HANDLERS 16u
/** @brief Semaphores the kernel holds. */
#define RL_EE_SEMAS 256u
/** @brief Replies of the IOP waiting for delivery. */
#define RL_EE_REPLIES 16u
/** @brief The IOP's RAM, where SIF DMA to the IOP lands. */
#define RL_EE_IOP_RAM 0x200000u

/** @brief An interrupt or DMAC handler. */
typedef struct rl_ee_handler {
    /** @brief Its id plus one, 0 when the slot is free. */
    uint32_t id;
    /** @brief The cause or channel. */
    uint32_t cause;
    /** @brief The guest function. */
    uint32_t fn;
    /** @brief Its argument. */
    uint32_t arg;
} rl_ee_handler;

/** @brief A semaphore. */
typedef struct rl_ee_sema {
    /** @brief Whether the slot is in use. */
    bool used;
    /** @brief Its count. */
    int32_t count;
    /** @brief Its largest count. */
    int32_t max;
    /** @brief Its initial count, for ReferSemaStatus. */
    int32_t init;
} rl_ee_sema;

/** @brief A SIF command the IOP sends: its packet, and data that lands in EE RAM with it. */
typedef struct rl_ee_reply {
    /** @brief The packet (header first). */
    uint8_t pkt[64];
    /** @brief Its size. */
    uint32_t size;
    /** @brief Where the data goes (EE physical address) and how much (0: none). */
    uint32_t dest, n;
    /** @brief The data. */
    uint8_t data[64];
} rl_ee_reply;

struct rl_ee {
    /** @brief RAM, then the scratchpad. */
    uint8_t *mem;
    /** @brief The IOP's RAM. */
    uint8_t *iop;
    /** @brief The guest thread. */
    struct rl_thread *t;
    /** @brief Where writes to stdout and stderr go. */
    rl_ee_sink *sink;
    /** @brief Its argument. */
    void *sink_user;
    /** @brief VU0 and VU1 memory, 0x11000000 to 0x1100FFFF. */
    uint8_t vu[0x10000];
    /** @brief The timers' registers (four timers of 0x800 bytes from 0x10000000), by word. */
    uint32_t timer[4][4];
    /** @brief The COP0 registers the runtime keeps. */
    uint32_t cop0[32];
    /** @brief The VU control registers the runtime keeps. */
    uint32_t vu_ctrl[32];
    /** @brief The heap's end (SetupHeap, EndOfHeap) and the main thread's stack. */
    uint32_t heap_end, stack, stack_size;
    /** @brief The INTC and DMAC handlers. */
    rl_ee_handler intc[RL_EE_HANDLERS], dmac[RL_EE_HANDLERS];
    /** @brief The next handler id. */
    uint32_t handler_id;
    /** @brief The INTC causes and DMAC channels enabled (_EnableIntc, _EnableDmac). */
    uint32_t intc_mask, dmac_mask;
    /** @brief The semaphores. */
    rl_ee_sema sema[RL_EE_SEMAS];
    /** @brief The SIF registers: the kernel's software ones (0x80000000 and up) and MAINADDR, SUBADDR, MSFLAG, SMFLAG. */
    uint32_t sif_soft[32], sif_reg[8];
    /** @brief Where the EE's SIF command layer receives (its pktbuf), as the EE wrote it; 0 before it said. */
    uint32_t ee_pktbuf;
    /** @brief The next SIF DMA id. */
    uint32_t dma_id;
    /** @brief IOP replies waiting for the SIF0 interrupt. */
    rl_ee_reply reply[RL_EE_REPLIES];
    /** @brief How many wait. */
    uint32_t replies;
    /** @brief Inside a kernel-run handler (no nested delivery). */
    bool in_handler;
};

/** @brief Runs the system call or exception of guard code at pc (kernel.c). */
int rl_ee_kernel_exception(rl_ee *m, rl_ctx *c, uint32_t code, uint64_t pc, uint32_t insn);
/** @brief The physical address of a kernel-map virtual address va, or UINT32_MAX for one with no memory. */
uint32_t rl_ee_phys(uint32_t va);
/** @brief Copies n bytes of guest memory at virtual va to dst; false when it is not RAM or the scratchpad. */
bool rl_ee_read_mem(rl_ee *m, uint32_t va, void *dst, uint32_t n);
/** @brief Copies n bytes from src to guest memory at virtual va; false when it is not RAM or the scratchpad. */
bool rl_ee_write_mem(rl_ee *m, uint32_t va, const void *src, uint32_t n);

#endif

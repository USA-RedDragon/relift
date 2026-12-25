/**
 * @file sh7604.h
 * @brief The SH7604's on-chip modules, shared by every machine built on the
 * chip: INTC, FRT, WDT, DIVU, DMAC (2 channels), the BSC registers, the cache
 * controller with its purge, address-array and data-array regions, SBYCR,
 * and the SCI and UBC registers (stored; no serial device and no breaks).
 * Hardware source: the Hitachi SH7604 Hardware Manual (ADE-602-085C rev 4.0).
 *
 * One rl_sh7604 per CPU. It is one rl_device on the guest's scheduler: the
 * guest maps the register range (RL_SH7604_REGS, 512 bytes from
 * 0xFFFFFE00) and the cache regions to it (rl_sh7604_map does both), and the
 * modules catch up to every access and run timed work from events. Times
 * are scheduler ticks; `ratio` ticks are one φ clock, the CPU clock.
 * Interrupts leave through irq_out with the highest pending level;
 * rl_sh7604_bind wires that, NMI and the acknowledge to a CPU of the SH
 * layer. Guests own only the memory map, the DMA bus and the wiring.
 *
 * Cache coherency: lifted code reads and writes memory directly, so the
 * model treats the cache as coherent (it never holds data the CPU sees).
 * The data array is 4 KiB of RAM at 0xC0000000 (the on-chip RAM software
 * uses with the cache off or in two-way mode), the address array (tags,
 * valid bits, LRU) is stored as software writes it at 0x60000000 with the way
 * from CCR, and the CCR purge and the associative purge at 0x40000000 clear
 * valid bits in it. Line fills from CPU reads are not modelled, so the
 * address array shows only what software wrote.
 */
#ifndef RELIFT_SH7604_H
#define RELIFT_SH7604_H

#include <relift/sched.h>
#include <relift/sh/abi.h>

#include <stdbool.h>
#include <stdint.h>

/** @brief The first on-chip register address and the size of the register range. */
#define RL_SH7604_REGS UINT64_C(0xFFFFFE00)
#define RL_SH7604_REGS_SIZE 0x200u
/** @brief The cache regions: associative purge, address array, data array (A31-A29 = 010, 011, 110). */
#define RL_SH7604_PURGE UINT64_C(0x40000000)
#define RL_SH7604_ADDRESS_ARRAY UINT64_C(0x60000000)
#define RL_SH7604_DATA_ARRAY UINT64_C(0xC0000000)
#define RL_SH7604_REGION_SIZE UINT64_C(0x20000000)

/** @brief On-chip interrupt sources in default priority order (manual table 5.4), for rl_sh7604_pending. */
enum rl_sh7604_source {
    RL_SH7604_SRC_DIVU,
    RL_SH7604_SRC_DMA0,
    RL_SH7604_SRC_DMA1,
    RL_SH7604_SRC_WDT,
    RL_SH7604_SRC_REF,
    RL_SH7604_SRC_SCI_ERI,
    RL_SH7604_SRC_SCI_RXI,
    RL_SH7604_SRC_SCI_TXI,
    RL_SH7604_SRC_SCI_TEI,
    RL_SH7604_SRC_FRT_ICI,
    RL_SH7604_SRC_FRT_OCI,
    RL_SH7604_SRC_FRT_OVI,
    RL_SH7604_SOURCES
};

/** @brief The machine around the chip. Every callback is optional. */
typedef struct rl_sh7604_bus {
    /** @brief Passed to every callback. */
    void *opaque;
    /** @brief A DMA read of size bytes (1, 2 or 4) at addr. NULL reads 0. */
    uint32_t (*read)(void *opaque, uint32_t addr, uint32_t size);
    /** @brief A DMA write of size bytes (1, 2 or 4) at addr. NULL drops it. */
    void (*write)(void *opaque, uint32_t addr, uint32_t size, uint32_t value);
    /** @brief Single address mode, device to memory: the datum the DACK device of channel ch gives. NULL gives 0. */
    uint32_t (*dack_read)(void *opaque, uint32_t ch, uint32_t size);
    /** @brief Single address mode, memory to device: the datum for the DACK device of channel ch. NULL drops it. */
    void (*dack_write)(void *opaque, uint32_t ch, uint32_t size, uint32_t value);
    /** @brief The highest pending level changed (0 for none). */
    void (*irq_out)(void *opaque, uint32_t level);
    /** @brief The vector the IRL device answers in external vector mode (ICR.VECMD = 1) for level. NULL auto-vectors. */
    uint32_t (*irl_vector)(void *opaque, uint32_t level);
    /** @brief The WDT overflowed in watchdog mode with RSTCSR.RSTE set: a reset of the chip, manual when RSTS is set. */
    void (*reset)(void *opaque, bool manual);
    /** @brief Channel ch met a misaligned address: DMAOR.AE is set and the DMA address error is the CPU's to take. */
    void (*dma_error)(void *opaque, uint32_t ch);
} rl_sh7604_bus;

/** @brief One DMA channel's registers and state. */
typedef struct rl_sh7604_dma {
    uint32_t sar, dar, tcr, chcr, vcr;
    uint8_t drcr;
    /** @brief The DREQ line is asserted (level detection) or units an edge granted (edge detection). */
    bool dreq;
    uint32_t granted;
    /** @brief CHCR bits read as 1 since the last write: only those clear on a 0 write. */
    uint32_t te_read;
} rl_sh7604_dma;

/** @brief One cache way: 64 entries of tag (bits 28-10), valid bit and per-entry LRU. */
typedef struct rl_sh7604_cache {
    uint32_t tag[4][64];
    uint8_t valid[4][64];
    uint8_t lru[64];
    uint8_t data[4096];
} rl_sh7604_cache;

/** @brief The chip. Fill bus, ratio and master before rl_sh7604_init. */
typedef struct rl_sh7604 {
    /** @brief The machine. */
    rl_sh7604_bus bus;
    /** @brief Scheduler ticks per φ clock. */
    uint32_t ratio;
    /** @brief The MD5 pin: master (BCR1.MASTER reads 0) or slave (1). */
    bool slave;
    /** @brief Scheduler ticks one DMA bus access takes (0 means ratio: one φ clock). */
    uint32_t dma_access_ticks;
    /** @brief The device the guest maps and the scheduler catches up. */
    rl_device dev;
    /** @brief The CPU rl_sh7604_bind wired, or NULL. */
    rl_ctx *cpu;

    /** @brief INTC. */
    uint16_t ipra, iprb, vcra, vcrb, vcrc, vcrd, vcrwdt, icr;
    uint8_t irl;
    bool nmi_pin;
    uint32_t out_level;

    /** @brief FRT. */
    uint16_t frc, ocra, ocrb, ficr;
    uint8_t tier, ftcsr, tcr, tocr, temp, ftcsr_read;
    bool fti;
    uint64_t frt_now;
    rl_event frt_ev;

    /** @brief WDT. */
    uint8_t wtcsr, wtcnt, rstcsr, wtcsr_read, rstcsr_read;
    uint64_t wdt_now;
    rl_event wdt_ev;

    /** @brief DIVU: registers, the result in flight and the tick it lands. */
    uint32_t dvsr, dvdnth, dvdntl, dvcr, vcrdiv;
    uint32_t res_h, res_l;
    bool busy, res_ovf;
    uint64_t done;
    /** @brief Ticks CPU accesses waited for a division in flight (the busy time). */
    uint64_t div_stall_ticks;
    rl_event div_ev;

    /** @brief DMAC. */
    rl_sh7604_dma dma[2];
    uint32_t dmaor, dmaor_read;
    uint32_t rr_next;
    uint64_t dma_now;
    rl_event dma_ev;

    /** @brief BSC (BCR1, BCR2, WCR, MCR, RTCSR, RTCNT, RTCOR). */
    uint16_t bsc[7];
    /** @brief CCR and SBYCR. */
    uint8_t ccr, sbycr;
    /** @brief SCI: SMR, BRR, SCR, TDR, SSR, RDR. */
    uint8_t sci[6];
    uint8_t ssr_read;
    /** @brief UBC registers at 0xFFFFFF40-0xFFFFFF7F, stored. */
    uint8_t ubc[64];

    /** @brief The cache arrays. */
    rl_sh7604_cache cache;
} rl_sh7604;

/** @brief Power-on state of every module; registers sh->dev with s. Returns 0, or -1 when s holds no more devices. */
RL_RUNTIME_API int rl_sh7604_init(rl_sh7604 *sh, rl_sched *s);
/**
 * @brief A reset of the chip: every register the manual initializes on reset. power_on is a reset from the RES pin,
 * which also initializes RSTCSR; a reset the WDT generated passes false, so RSTCSR keeps WOVF.
 */
RL_RUNTIME_API void rl_sh7604_reset(rl_sh7604 *sh, bool power_on);
/** @brief Maps the register range and the purge, address-array and data-array regions to sh->dev. Returns 0 or -1. */
RL_RUNTIME_API int rl_sh7604_map(rl_sh7604 *sh, rl_sched *s, uint64_t observers);

/** @brief A read of size bytes at addr (any mapped region) at tick now: what the device read does. */
RL_RUNTIME_API uint64_t rl_sh7604_read(rl_sh7604 *sh, uint64_t addr, uint32_t size, uint64_t now);
/** @brief A write of size bytes at addr at tick now: what the device write does. */
RL_RUNTIME_API void rl_sh7604_write(rl_sh7604 *sh, uint64_t addr, uint32_t size, uint64_t value, uint64_t now);
/** @brief Brings every module to tick now (the device's catch-up). */
RL_RUNTIME_API void rl_sh7604_catch_up(rl_sh7604 *sh, uint64_t now);

/** @brief The IRL3-IRL0 lines carry level (0 to 15) from tick now. */
RL_RUNTIME_API void rl_sh7604_irl(rl_sh7604 *sh, uint32_t level, uint64_t now);
/** @brief The NMI pin goes to level at tick now; the edge ICR.NMIE selects requests NMI and sets DMAOR.NMIF. Returns true on that edge. */
RL_RUNTIME_API bool rl_sh7604_nmi(rl_sh7604 *sh, bool level, uint64_t now);
/** @brief The FTI pin goes to level at tick now; the edge TCR.IEDG selects captures FRC into FICR. */
RL_RUNTIME_API void rl_sh7604_fti(rl_sh7604 *sh, bool level, uint64_t now);
/** @brief DREQ of channel ch goes to level at tick now (CHCR.DS and DL select level or edge detection). */
RL_RUNTIME_API void rl_sh7604_dreq(rl_sh7604 *sh, uint32_t ch, bool level, uint64_t now);

/** @brief The highest pending level (0 for none). */
RL_RUNTIME_API uint32_t rl_sh7604_level(const rl_sh7604 *sh);
/** @brief The source the CPU takes at level (1 to 15, 16 for NMI), and its vector: the acknowledge. */
RL_RUNTIME_API uint32_t rl_sh7604_ack(rl_sh7604 *sh, uint32_t level);
/** @brief The on-chip sources requesting now, a bit per rl_sh7604_source. */
RL_RUNTIME_API uint32_t rl_sh7604_pending(const rl_sh7604 *sh);

/**
 * @brief Wires sh to the SH layer's CPU c: irq_out drives rl_sh_irq, NMI edges rl_sh_nmi, and ints (filled here,
 * owned by the caller, line given) acknowledges through rl_sh7604_ack. Call before rl_sh_attach with the same ints.
 */
RL_RUNTIME_API void rl_sh7604_bind(rl_sh7604 *sh, rl_ctx *c, rl_sh_ints *ints, uint32_t line);

#endif

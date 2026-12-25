/**
 * @file dc.h
 * @brief The Dreamcast machine over the core only: the SH-4's address
 * decode (P0/U0, P1, P2, P3, P4), the physical areas 0 to 7 with the
 * mirrors the hardware decodes, the SH-4 on-chip modules (CCN, store
 * queues, cache and TLB arrays, operand cache RAM, BSC, DMAC registers,
 * CPG/WDT, RTC, INTC, TMU, SCIF) and the Holly system bus (interrupt
 * status and masks, SB registers, the SPG line counter that raises the
 * vertical and horizontal blank interrupts).
 *
 * The machine knows no CPU. A run layer passes a virtual address to
 * rl_dc_read or rl_dc_write; lifted code reaches main RAM directly through
 * rl_dc_ram. Time comes from a scheduler CPU at one tick per SH-4 cycle
 * (200 MHz); the peripheral clock Pphi is a quarter of it (50 MHz), as the
 * Dreamcast's FRQCR sets it. An access no device answers, or one a stage
 * has not implemented yet, calls the stop hook (rl_dc_set_stop) with a
 * named kind; the default hook is rl_stop.
 *
 * Facts: Hitachi SH7750 Series Hardware Manual (ADE-602-124E), sections
 * 3 (address space), 4 (caches and store queues), 12 (TMU), 15 (SCIF),
 * 19 (INTC), 13 (BSC port A); KallistiOS kernel/arch/dreamcast/include
 * (asic.h, video.h, pvr_regs.h; BSD-3) for the Holly registers. Memory is
 * little-endian.
 */
#ifndef RELIFT_DC_H
#define RELIFT_DC_H

#include <relift/abi_core.h>
#include <relift/sched.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief Bytes of main RAM (area 3). */
#define RL_DC_RAM_SIZE 0x1000000u
/** @brief Bytes of video RAM (area 1). */
#define RL_DC_VRAM_SIZE 0x800000u
/** @brief Bytes of the AICA's wave RAM. */
#define RL_DC_WAVE_SIZE 0x200000u
/** @brief Bytes of the boot ROM. */
#define RL_DC_BIOS_SIZE 0x200000u
/** @brief Bytes of the flash. */
#define RL_DC_FLASH_SIZE 0x20000u
/** @brief Bytes of the operand cache used as RAM (CCR.ORA). */
#define RL_DC_OCRAM_SIZE 0x2000u
/** @brief SH-4 cycles per second; one scheduler tick is one cycle. */
#define RL_DC_CPU_HZ 200000000u
/** @brief SH-4 cycles per Pphi cycle (Pphi = 50 MHz). */
#define RL_DC_PPHI_DIV 4u

/** @brief The scheduler line the INTC raises while an interrupt with a priority above 0 is requested. */
#define RL_DC_LINE_INTC 0u

/** @brief Physical addresses of the map (29 bits). */
#define RL_DC_BIOS_BASE 0x00000000u
#define RL_DC_FLASH_BASE 0x00200000u
#define RL_DC_SB_BASE 0x005F6800u
#define RL_DC_GDROM_BASE 0x005F7000u
#define RL_DC_PVR_BASE 0x005F8000u
#define RL_DC_PVR_END 0x005FA000u
#define RL_DC_AICA_BASE 0x00700000u
#define RL_DC_AICA_RTC 0x00710000u
#define RL_DC_WAVE_BASE 0x00800000u
#define RL_DC_VRAM64_BASE 0x04000000u
#define RL_DC_VRAM32_BASE 0x05000000u
#define RL_DC_RAM_BASE 0x0C000000u
#define RL_DC_TA_FIFO 0x10000000u
#define RL_DC_TA_YUV 0x10800000u
#define RL_DC_TA_TEX 0x11000000u

/** @brief Holly SB registers (physical addresses). */
enum {
    RL_DC_SB_C2DSTAT = 0x005F6800u,
    RL_DC_SB_C2DLEN = 0x005F6804u,
    RL_DC_SB_C2DST = 0x005F6808u,
    RL_DC_SB_LMMODE0 = 0x005F6884u,
    RL_DC_SB_LMMODE1 = 0x005F6888u,
    RL_DC_SB_ISTNRM = 0x005F6900u,
    RL_DC_SB_ISTEXT = 0x005F6904u,
    RL_DC_SB_ISTERR = 0x005F6908u,
    RL_DC_SB_IML2NRM = 0x005F6910u,
    RL_DC_SB_IML4NRM = 0x005F6920u,
    RL_DC_SB_IML6NRM = 0x005F6930u,
    RL_DC_PVR_ID = 0x005F8000u,
    RL_DC_PVR_REVISION = 0x005F8004u,
    RL_DC_FB_R_CTRL = 0x005F8044u,
    RL_DC_SPG_HBLANK_INT = 0x005F80C8u,
    RL_DC_SPG_VBLANK_INT = 0x005F80CCu,
    RL_DC_SPG_CONTROL = 0x005F80D0u,
    RL_DC_SPG_LOAD = 0x005F80D8u,
    RL_DC_SPG_VBLANK = 0x005F80DCu,
    RL_DC_SPG_STATUS = 0x005F810Cu,
};

/** @brief ISTNRM bits raised by the machine and by later stages (KallistiOS asic.h). */
#define RL_DC_NRM_RENDER_VIDEO (1u << 0)
#define RL_DC_NRM_RENDER_ISP (1u << 1)
#define RL_DC_NRM_RENDER_TSP (1u << 2)
#define RL_DC_NRM_VBLANK_IN (1u << 3)
#define RL_DC_NRM_VBLANK_OUT (1u << 4)
#define RL_DC_NRM_HBLANK (1u << 5)
/** @brief The bits of ISTNRM a device can raise; bit 30 and 31 summarize ISTEXT and ISTERR. */
#define RL_DC_NRM_ALL 0x003FFFFFu
#define RL_DC_EXT_ALL 0x0000000Fu
#define RL_DC_ERR_ALL 0xFFFFFFFFu

/** @brief SH-4 on-chip registers at their P4 addresses. */
#define RL_DC_PTEH 0xFF000000u
#define RL_DC_PTEL 0xFF000004u
#define RL_DC_TTB 0xFF000008u
#define RL_DC_TEA 0xFF00000Cu
#define RL_DC_MMUCR 0xFF000010u
#define RL_DC_BASRA 0xFF000014u
#define RL_DC_BASRB 0xFF000018u
#define RL_DC_CCR 0xFF00001Cu
#define RL_DC_TRA 0xFF000020u
#define RL_DC_EXPEVT 0xFF000024u
#define RL_DC_INTEVT 0xFF000028u
#define RL_DC_PTEA 0xFF000034u
#define RL_DC_QACR0 0xFF000038u
#define RL_DC_QACR1 0xFF00003Cu
#define RL_DC_PCTRA 0xFF80002Cu
#define RL_DC_PDTRA 0xFF800030u
#define RL_DC_SAR2 0xFFA00020u
#define RL_DC_DAR2 0xFFA00024u
#define RL_DC_DMATCR2 0xFFA00028u
#define RL_DC_CHCR2 0xFFA0002Cu
#define RL_DC_DMAOR 0xFFA00040u
#define RL_DC_RCR2 0xFFC8003Cu
#define RL_DC_R64CNT 0xFFC80000u
#define RL_DC_ICR 0xFFD00000u
#define RL_DC_IPRA 0xFFD00004u
#define RL_DC_IPRB 0xFFD00008u
#define RL_DC_IPRC 0xFFD0000Cu
#define RL_DC_TOCR 0xFFD80000u
#define RL_DC_TSTR 0xFFD80004u
/** @brief TCORn, TCNTn and TCRn are at this plus 12 * n, plus 0, 4 and 8. */
#define RL_DC_TCOR0 0xFFD80008u
#define RL_DC_TCPR2 0xFFD8002Cu
#define RL_DC_SCSMR2 0xFFE80000u
#define RL_DC_SCBRR2 0xFFE80004u
#define RL_DC_SCSCR2 0xFFE80008u
#define RL_DC_SCFTDR2 0xFFE8000Cu
#define RL_DC_SCFSR2 0xFFE80010u
#define RL_DC_SCFRDR2 0xFFE80014u
#define RL_DC_SCFCR2 0xFFE80018u
#define RL_DC_SCFDR2 0xFFE8001Cu
#define RL_DC_SCSPTR2 0xFFE80020u
#define RL_DC_SCLSR2 0xFFE80024u

/** @brief The INTC's on-chip interrupt sources, in the default priority order of SH7750 manual table 19.5. */
typedef enum rl_dc_irq {
    RL_DC_IRQ_HUDI,
    RL_DC_IRQ_GPIO,
    RL_DC_IRQ_DMTE0,
    RL_DC_IRQ_DMTE1,
    RL_DC_IRQ_DMTE2,
    RL_DC_IRQ_DMTE3,
    RL_DC_IRQ_DMAE,
    RL_DC_IRQ_TUNI0,
    RL_DC_IRQ_TUNI1,
    RL_DC_IRQ_TUNI2,
    RL_DC_IRQ_TICPI2,
    RL_DC_IRQ_ATI,
    RL_DC_IRQ_PRI,
    RL_DC_IRQ_CUI,
    RL_DC_IRQ_SCI_ERI,
    RL_DC_IRQ_SCI_RXI,
    RL_DC_IRQ_SCI_TXI,
    RL_DC_IRQ_SCI_TEI,
    RL_DC_IRQ_SCIF_ERI,
    RL_DC_IRQ_SCIF_RXI,
    RL_DC_IRQ_SCIF_BRI,
    RL_DC_IRQ_SCIF_TXI,
    RL_DC_IRQ_ITI,
    RL_DC_IRQ_RCMI,
    RL_DC_IRQ_ROVI,
    RL_DC_IRQ_COUNT,
} rl_dc_irq;

/** @brief The video cable PDTRA bits 9:8 report (KallistiOS video.h: CT_VGA, CT_RGB, CT_COMPOSITE). */
typedef enum rl_dc_cable {
    RL_DC_CABLE_VGA = 0,
    RL_DC_CABLE_RGB = 2,
    RL_DC_CABLE_COMPOSITE = 3,
} rl_dc_cable;

/** @brief The machine; opaque. */
typedef struct rl_dc rl_dc;

/**
 * @brief Called on an access no device answers or a feature a stage has not
 * implemented: kind names it ("dreamcast-unmapped", "dreamcast-unimplemented",
 * ...), msg says what. When it returns, a read gives 0 and a write is dropped.
 */
typedef void rl_dc_stop_fn(void *user, const char *kind, const char *msg);
/** @brief Receives each byte the SCIF transmits. */
typedef void rl_dc_scif_sink(void *user, uint8_t byte);
/**
 * @brief Receives a write to area 4's TA FIFO or YUV converter (physical
 * address addr, size bytes of value). Unset, such a write stops.
 */
typedef void rl_dc_ta_sink(void *user, uint32_t addr, uint32_t size, uint64_t value);

/** @brief Creates a machine at power-on reset with zeroed memories, no BIOS image and the given cable, or NULL. */
RL_RUNTIME_API rl_dc *rl_dc_create(rl_dc_cable cable);
/** @brief Frees the machine. */
RL_RUNTIME_API void rl_dc_destroy(rl_dc *m);
/** @brief Sets the stop hook; NULL restores the default, which calls rl_stop. */
RL_RUNTIME_API void rl_dc_set_stop(rl_dc *m, rl_dc_stop_fn *fn, void *user);
/** @brief Installs a boot ROM image of size bytes (at most RL_DC_BIOS_SIZE; the rest reads 0), or removes it with NULL. */
RL_RUNTIME_API void rl_dc_set_bios(rl_dc *m, const uint8_t *image, size_t size);
/** @brief Sets where SCIF output goes, or NULL to keep it only in the capture buffer. */
RL_RUNTIME_API void rl_dc_set_scif_sink(rl_dc *m, rl_dc_scif_sink *fn, void *user);
/** @brief Everything the SCIF has transmitted since creation, and its length in *len. */
RL_RUNTIME_API const uint8_t *rl_dc_scif_output(const rl_dc *m, size_t *len);
/** @brief Puts a byte into the SCIF receive FIFO; false when the FIFO (16 bytes) is full, which sets SCLSR2.ORER. */
RL_RUNTIME_API bool rl_dc_scif_receive(rl_dc *m, uint8_t byte);
/** @brief Sets the receiver of TA FIFO and YUV writes. */
RL_RUNTIME_API void rl_dc_set_ta_sink(rl_dc *m, rl_dc_ta_sink *fn, void *user);

/**
 * @brief Attaches the machine to scheduler s and the CPU k that runs at one
 * tick per SH-4 cycle: its timers and the SPG post their events on s, and
 * the INTC drives RL_DC_LINE_INTC.
 */
RL_RUNTIME_API void rl_dc_attach(rl_dc *m, rl_sched *s, rl_sched_cpu *k);
/** @brief The SH-4 cycle the machine is at. */
RL_RUNTIME_API uint64_t rl_dc_now(const rl_dc *m);

/** @brief Main RAM, RL_DC_RAM_SIZE bytes. */
RL_RUNTIME_API uint8_t *rl_dc_ram(rl_dc *m);
/** @brief Video RAM, RL_DC_VRAM_SIZE bytes in the order of the 64-bit path. */
RL_RUNTIME_API uint8_t *rl_dc_vram(rl_dc *m);
/** @brief Wave RAM, RL_DC_WAVE_SIZE bytes. */
RL_RUNTIME_API uint8_t *rl_dc_wave(rl_dc *m);
/** @brief Flash, RL_DC_FLASH_SIZE bytes. */
RL_RUNTIME_API uint8_t *rl_dc_flash(rl_dc *m);
/** @brief The offset in rl_dc_vram of byte off (below RL_DC_VRAM_SIZE) of the 32-bit path. */
RL_RUNTIME_API uint32_t rl_dc_vram32_offset(uint32_t off);

/**
 * @brief Reads size bytes (1, 2, 4 or 8) at virtual address addr. A
 * misaligned address, an address no device answers or a P0/P3 address
 * while MMUCR.AT is 1 calls the stop hook.
 */
RL_RUNTIME_API uint64_t rl_dc_read(rl_dc *m, uint32_t addr, uint32_t size);
/** @brief The write twin of rl_dc_read. */
RL_RUNTIME_API void rl_dc_write(rl_dc *m, uint32_t addr, uint32_t size, uint64_t value);
/** @brief rl_dc_read of one byte. */
RL_RUNTIME_API uint8_t rl_dc_read8(rl_dc *m, uint32_t addr);
/** @brief rl_dc_read of a word. */
RL_RUNTIME_API uint16_t rl_dc_read16(rl_dc *m, uint32_t addr);
/** @brief rl_dc_read of a longword. */
RL_RUNTIME_API uint32_t rl_dc_read32(rl_dc *m, uint32_t addr);
/** @brief rl_dc_read of a quadword (FMOV with FPSCR.SZ 1). */
RL_RUNTIME_API uint64_t rl_dc_read64(rl_dc *m, uint32_t addr);
/** @brief rl_dc_write of one byte. */
RL_RUNTIME_API void rl_dc_write8(rl_dc *m, uint32_t addr, uint8_t v);
/** @brief rl_dc_write of a word. */
RL_RUNTIME_API void rl_dc_write16(rl_dc *m, uint32_t addr, uint16_t v);
/** @brief rl_dc_write of a longword. */
RL_RUNTIME_API void rl_dc_write32(rl_dc *m, uint32_t addr, uint32_t v);
/** @brief rl_dc_write of a quadword. */
RL_RUNTIME_API void rl_dc_write64(rl_dc *m, uint32_t addr, uint64_t v);

/**
 * @brief The PREF of a store queue address (0xE0000000 to 0xE3FFFFFF): writes
 * the 32 bytes of queue (addr bit 5) to the external address that addr bits
 * 25:5 and QACRn bits 4:2 form, as four quadwords.
 */
RL_RUNTIME_API void rl_dc_sq_flush(rl_dc *m, uint32_t addr);

/** @brief Asserts or deasserts an on-chip interrupt source. */
RL_RUNTIME_API void rl_dc_intc_set(rl_dc *m, rl_dc_irq src, bool on);
/**
 * @brief The interrupt the SH-4 takes with SR.IMASK imask: its INTEVT code,
 * with its priority in *level, or 0 when none is above imask. IRL requests
 * come from Holly (rl_dc_irl).
 */
RL_RUNTIME_API uint32_t rl_dc_intc_next(const rl_dc *m, uint32_t imask, uint32_t *level);
/** @brief Records the INTEVT code of an accepted interrupt in CCN.INTEVT. */
RL_RUNTIME_API void rl_dc_intc_accept(rl_dc *m, uint32_t intevt);
/** @brief The level-encoded IRL3-0 value Holly drives: 9, 11 or 13 for its level 6, 4 or 2 masks, 15 for none. */
RL_RUNTIME_API uint32_t rl_dc_irl(const rl_dc *m);

/** @brief Sets bits of ISTNRM (a Holly event: render done, DMA end, ...). */
RL_RUNTIME_API void rl_dc_holly_raise(rl_dc *m, uint32_t nrm_bits);
/** @brief Sets bits of ISTERR. */
RL_RUNTIME_API void rl_dc_holly_error(rl_dc *m, uint32_t err_bits);
/** @brief Sets ISTEXT to the levels of the external sources (GD-ROM, AICA, modem, expansion), bits 3:0. */
RL_RUNTIME_API void rl_dc_holly_ext(rl_dc *m, uint32_t ext);
/** @brief Vertical blank-in interrupts raised since attach. */
RL_RUNTIME_API uint64_t rl_dc_vblanks(const rl_dc *m);

#endif
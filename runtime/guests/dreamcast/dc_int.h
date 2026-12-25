/**
 * @file dc_int.h
 * @brief The machine's state and the functions its files share (dc.h).
 */
#ifndef RELIFT_DC_INT_H
#define RELIFT_DC_INT_H

#include "dc.h"

#include <relift/memory_le.h>

/** @brief Words of Holly SB register storage, 0x005F6800 to 0x005F7FFF. */
#define DC_SB_WORDS 0x600u
/** @brief Words of PVR register storage, 0x005F8000 to 0x005F9FFF. */
#define DC_PVR_WORDS 0x800u
/** @brief Most entries of the plain on-chip register table (onchip.c). */
#define DC_ONCHIP_REGS 96u

/**
 * @brief One TMU channel. While started, the count is base_count at base_tick
 * and falls by one every tpc ticks; the next underflow is at next_unf.
 */
typedef struct dc_tmu_ch {
    uint32_t tcor, tcnt, tcr;
    uint64_t base_tick, next_unf, tpc;
    uint32_t base_count;
    bool running;
    rl_event ev;
    rl_dc *m;
    uint32_t index;
} dc_tmu_ch;

/** @brief A plain on-chip register: its address, reset value, the bits a write changes, the access sizes it takes and its kind. */
typedef struct dc_reg {
    uint32_t addr;
    uint32_t reset;
    uint32_t wmask;
    uint8_t sizes;
    uint8_t kind;
} dc_reg;

struct rl_dc {
    uint8_t *ram, *vram, *wave, *flash, *bios;
    bool has_bios;
    uint8_t ocram[RL_DC_OCRAM_SIZE];
    rl_dc_cable cable;

    rl_dc_stop_fn *stop;
    void *stop_user;

    rl_sched *s;
    rl_sched_cpu *k;

    uint32_t sq[2][8];
    uint32_t utlb_addr[64], utlb_data1[64], utlb_data2[64];
    uint32_t itlb_addr[4], itlb_data1[4], itlb_data2[4];
    uint32_t ic_addr[256], ic_data[256][8];
    uint32_t oc_addr[512], oc_data[512][8];

    uint32_t onchip[DC_ONCHIP_REGS];
    uint32_t ccr, mmucr;
    uint32_t sb[DC_SB_WORDS];
    uint32_t pvr[DC_PVR_WORDS];

    uint16_t icr, ipr[3];
    uint32_t irq_on;
    bool intc_line;

    uint8_t tocr, tstr;
    dc_tmu_ch tmu[3];

    uint16_t scsmr, scscr, scfsr, scfcr, scsptr, sclsr;
    uint8_t scbrr;
    uint8_t rx[16];
    uint32_t rx_head, rx_count;
    uint8_t *tx_log;
    size_t tx_len, tx_cap;
    rl_dc_scif_sink *scif_sink;
    void *scif_user;

    rl_dc_ta_sink *ta_sink;
    void *ta_user;

    uint32_t istnrm, istext, isterr;

    rl_event line_ev;
    bool spg_running;
    uint64_t line_tick, next_line_tick;
    uint32_t line, field;
    uint64_t line_num, line_den, line_frac;
    uint64_t vblanks;
};

/** @brief Calls the stop hook with a formatted message. */
void dc_stop(rl_dc *m, const char *kind, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
/** @brief The scheduler tick the machine is at: the attached CPU's, else 0. */
uint64_t dc_now(const rl_dc *m);
/** @brief True when size (1, 2, 4 or 8) is one of the sizes in mask (bit 0 for 1 byte, 1 for 2, 2 for 4, 3 for 8). */
bool dc_size_ok(uint32_t size, uint8_t mask);

/** @brief Reads an access to P4's on-chip register space (0xFF000000 and up) or its area 7 twin. */
uint64_t dc_onchip_read(rl_dc *m, uint32_t addr, uint32_t size);
/** @brief Writes an on-chip register. */
void dc_onchip_write(rl_dc *m, uint32_t addr, uint32_t size, uint64_t v);
/** @brief Reads the cache and TLB arrays (0xF0000000 to 0xF7FFFFFF). */
uint64_t dc_array_read(rl_dc *m, uint32_t addr, uint32_t size);
/** @brief Writes the cache and TLB arrays. */
void dc_array_write(rl_dc *m, uint32_t addr, uint32_t size, uint64_t v);
/** @brief The stored value of a plain on-chip register, without side effects. */
uint32_t dc_reg_peek(const rl_dc *m, uint32_t addr);
/** @brief Sets the stored value of a plain on-chip register. */
void dc_reg_poke(rl_dc *m, uint32_t addr, uint32_t v);
/** @brief Resets the on-chip registers. */
void dc_onchip_reset(rl_dc *m);

/** @brief Reads a Holly SB register (0x005F6800 to 0x005F7FFF, without the GD-ROM block). */
uint64_t dc_sb_read(rl_dc *m, uint32_t addr, uint32_t size);
/** @brief Writes a Holly SB register. */
void dc_sb_write(rl_dc *m, uint32_t addr, uint32_t size, uint64_t v);
/** @brief Reads a PVR register (0x005F8000 to 0x005F9FFF). */
uint64_t dc_pvr_read(rl_dc *m, uint32_t addr, uint32_t size);
/** @brief Writes a PVR register. */
void dc_pvr_write(rl_dc *m, uint32_t addr, uint32_t size, uint64_t v);
/** @brief Resets the SB and PVR registers. */
void dc_holly_reset(rl_dc *m);
/** @brief Starts or restarts the SPG line counter once attached and SPG_LOAD is programmed. */
void dc_spg_start(rl_dc *m);

/** @brief Recomputes the INTC line from the requests and Holly's IRL. */
void dc_intc_update(rl_dc *m);
/** @brief Reads ICR, IPRA, IPRB or IPRC. */
uint32_t dc_intc_read(rl_dc *m, uint32_t addr);
/** @brief Writes ICR, IPRA, IPRB or IPRC. */
void dc_intc_write(rl_dc *m, uint32_t addr, uint32_t v);
/** @brief Sets the INTC to its reset state. */
void dc_intc_reset(rl_dc *m);

/** @brief Reads a TMU register. */
uint32_t dc_tmu_read(rl_dc *m, uint32_t addr);
/** @brief Writes a TMU register. */
void dc_tmu_write(rl_dc *m, uint32_t addr, uint32_t v);
/** @brief Sets the TMU to its reset state. */
void dc_tmu_reset(rl_dc *m);
/** @brief Re-posts the TMU events after attach. */
void dc_tmu_attach(rl_dc *m);
/** @brief The access sizes a TMU register takes (dc_size_ok mask), or 0 for no register. */
uint8_t dc_tmu_sizes(uint32_t addr);

/** @brief Reads a SCIF register. */
uint32_t dc_scif_read(rl_dc *m, uint32_t addr);
/** @brief Writes a SCIF register. */
void dc_scif_write(rl_dc *m, uint32_t addr, uint32_t v);
/** @brief Sets the SCIF to its reset state. */
void dc_scif_reset(rl_dc *m);
/** @brief The access sizes a SCIF register takes (dc_size_ok mask), or 0 for no register. */
uint8_t dc_scif_sizes(uint32_t addr);

#endif

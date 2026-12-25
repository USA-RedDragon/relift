/**
 * @file saturn_int.h
 * @brief The Saturn machine's internals shared by its files: the machine
 * state, the devices on the scheduler and the entries between bus, SMPC,
 * SCU, VDP2 timing, the SH-2 pair and the HLE BIOS.
 */
#ifndef RELIFT_SATURN_INT_H
#define RELIFT_SATURN_INT_H

#include "saturn.h"
#include "sh.h"
#include "sh7604/sh7604.h"

/** @brief A device of the machine: the scheduler's record and its machine. */
typedef struct sat_dev {
    rl_device dev;
    rl_saturn *m;
} sat_dev;

/** @brief An event of the machine. */
typedef struct sat_event {
    rl_event ev;
    rl_saturn *m;
} sat_event;

/** @brief The SH-2 side of one CPU: the machine view the SH layer calls back into. */
typedef struct sat_cpu {
    rl_saturn *m;
    unsigned id;
    rl_sh_ints ints;
    struct rl_thread *t;
} sat_cpu;

/** @brief SCU interrupt sources (IST bits) that the machine raises. */
enum {
    SCU_VBLANK_IN = 0,
    SCU_VBLANK_OUT = 1,
    SCU_HBLANK_IN = 2,
    SCU_TIMER0 = 3,
    SCU_TIMER1 = 4,
    SCU_DSP_END = 5,
    SCU_SOUND = 6,
    SCU_SMPC = 7,
    SCU_PAD = 8,
    SCU_DMA2 = 9,
    SCU_DMA1 = 10,
    SCU_DMA0 = 11,
    SCU_DMA_ILLEGAL = 12,
    SCU_SPRITE_END = 13,
};

/** @brief DMA start factors (DxFT). */
enum {
    SCU_FT_VBLANK_IN = 0,
    SCU_FT_VBLANK_OUT = 1,
    SCU_FT_HBLANK_IN = 2,
    SCU_FT_TIMER0 = 3,
    SCU_FT_TIMER1 = 4,
    SCU_FT_SOUND = 5,
    SCU_FT_SPRITE = 6,
    SCU_FT_GO = 7,
};

/** @brief One SCU DMA level's registers. */
typedef struct scu_dma {
    uint32_t r, w, c, ad, en, md;
} scu_dma;

/** @brief The SCU. */
typedef struct sat_scu {
    scu_dma dma[3];
    uint32_t ist, ims;
    uint32_t t0c, t1s, t1md;
    uint32_t t0;
    bool t0_line;
    uint32_t aiack, asr0, asr1, aref, rsel;
    uint32_t ppaf, pda;
    uint32_t prog[256];
    uint32_t data[4][64];
    sat_event t1_ev;
} sat_scu;

/** @brief SMPC command phases. */
enum {
    SMPC_IDLE,
    SMPC_BUSY,
    SMPC_INTBACK_WAIT,
    SMPC_INTBACK_PERIPH,
};

/** @brief The SMPC. */
typedef struct sat_smpc {
    uint8_t ireg[7];
    uint8_t oreg[32];
    uint8_t comreg, sr, sf;
    uint8_t pdr[2], ddr[2], iosel, exle;
    uint8_t smem[4];
    uint8_t phase;
    uint8_t cmd;
    bool ste, resd, dotsel352, sound_on, cd_on, mshnmi;
    uint8_t cont;
    int64_t rtc_base;
    uint64_t rtc_tick;
    uint32_t commands;
    sat_event ev;
} sat_smpc;

/** @brief The VDP2 screen timing and register file. */
typedef struct sat_vdp2 {
    uint16_t regs[0x100];
    uint32_t line;
    uint64_t line_start;
    uint32_t dots;
    uint32_t frames;
    bool exltfg;
    sat_event line_ev;
    sat_event hblank_ev;
} sat_vdp2;

/** @brief The machine. */
struct rl_saturn {
    rl_saturn_config cfg;
    rl_sched *sched;
    rl_sched_cpu *cpu[RL_SATURN_CPUS];
    rl_sh7604 sh[2];
    sat_cpu sc[2];
    uint8_t *mem;
    bool ordered;

    uint8_t *region[RL_SATURN_REGIONS];
    uint8_t vdp1_regs[0x20];
    uint8_t scsp_regs[0x1000];
    uint8_t cd_regs[0x40];

    sat_dev d_smpc, d_scu, d_vdp2, d_misc, d_onchip;
    sat_scu scu;
    sat_smpc smpc;
    sat_vdp2 vdp2;

    bool slave_on;
    bool slave_restart;
    bool slave_bell;
    bool slave_spawned;
    uint64_t slave_on_at;
    uint8_t slave_irl;
    bool fti[2];

    uint32_t stack_slave;
    uint32_t uint_fn[32];
    uint8_t sem[256];
    uint32_t sysck;
    uint64_t width_drops;
};

/** @brief The key of a scheduler range of one CPU's on-chip modules: cpu + 1 in bits 32 and up. */
static inline uint64_t sat_key(unsigned cpu) { return (uint64_t)(cpu + 1u) << 32; }

/** @brief Physical address of addr in the cache and cache-through areas (A31-A29 = 000 or 001), or UINT32_MAX. */
static inline uint32_t sat_phys(uint32_t addr) { return addr >> 30 == 0 ? addr & 0x07FFFFFFu : UINT32_MAX; }

/** @brief Big-endian load and store of size bytes. */
static inline uint32_t sat_get(const uint8_t *p, uint32_t size)
{
    uint32_t v = 0;
    for (uint32_t i = 0; i < size; i++)
        v = v << 8 | p[i];
    return v;
}

static inline void sat_put(uint8_t *p, uint32_t size, uint32_t v)
{
    for (uint32_t i = 0; i < size; i++)
        p[i] = (uint8_t)(v >> (8u * (size - 1u - i)));
}

/** @brief The tick cpu is at, or the scheduler's time when cpu has no clock. */
uint64_t sat_now(const rl_saturn *m, unsigned cpu);
/** @brief Ticks of us microseconds at the current SH-2 clock. */
uint64_t sat_us(const rl_saturn *m, uint64_t us);
/** @brief The memory byte at physical address p for size bytes, or NULL when p is not memory. */
uint8_t *sat_mem_at(rl_saturn *m, uint32_t p, uint32_t size, bool write);
/** @brief Whether physical address p (size bytes) is plain memory. */
bool sat_is_mem(uint32_t p);
/** @brief Memory, BIOS window and backup RAM accesses at physical p: false when p is a device. */
bool sat_mem_access(rl_saturn *m, uint32_t p, uint32_t size, uint32_t *v, bool write);
/** @brief A read of size bytes by the SCU or an on-chip DMAC at physical address p, at tick now. */
uint32_t sat_bus_read(rl_saturn *m, uint32_t p, uint32_t size, uint64_t now);
/** @brief The write twin of sat_bus_read. */
void sat_bus_write(rl_saturn *m, uint32_t p, uint32_t size, uint32_t v, uint64_t now);
/** @brief Orders cpu's next access against the other SH-2 when ordering is on and the other may observe it. */
void sat_order(rl_saturn *m, unsigned cpu);

int sat_bus_attach(rl_saturn *m);

void sat_scu_reset(rl_saturn *m);
int sat_scu_attach(rl_saturn *m);
uint32_t sat_scu_read(rl_saturn *m, uint32_t off, uint32_t size, uint64_t now);
void sat_scu_write(rl_saturn *m, uint32_t off, uint32_t size, uint32_t v, uint64_t now);
/** @brief Source bit raises its IST bit at tick now and starts DMA levels waiting for its factor. */
void sat_scu_raise(rl_saturn *m, unsigned bit, uint64_t now);
/** @brief The highest unmasked pending source, or -1. */
int sat_scu_top(const rl_saturn *m);
/** @brief The master took the SCU's interrupt: the source presented drops its request. */
void sat_scu_ack(rl_saturn *m, uint64_t now);
/** @brief The vector of the source presented at level (SH7604 external vector mode). */
uint32_t sat_scu_vector(rl_saturn *m, uint32_t level);
/** @brief The SCU's view of an H-blank-in at tick now on line (timers). */
void sat_scu_hblank(rl_saturn *m, uint64_t now);
/** @brief V-blank-out: timer 0 clears. */
void sat_scu_vblank_out(rl_saturn *m, uint64_t now);

void sat_smpc_reset(rl_saturn *m);
int sat_smpc_attach(rl_saturn *m);
uint8_t sat_smpc_read(rl_saturn *m, uint32_t reg, uint64_t now);
void sat_smpc_write(rl_saturn *m, uint32_t reg, uint8_t v, uint64_t now);
/** @brief The RTC as BCD bytes: year 1000s/100s, year 10s/1s, weekday << 4 | month, day, hour, minute, second. */
void sat_smpc_rtc(rl_saturn *m, uint64_t now, uint8_t out[7]);

void sat_vdp2_reset(rl_saturn *m);
int sat_vdp2_attach(rl_saturn *m);
uint32_t sat_vdp2_read(rl_saturn *m, uint32_t off, uint32_t size, uint64_t now);
void sat_vdp2_write(rl_saturn *m, uint32_t off, uint32_t size, uint32_t v, uint64_t now);
/** @brief The dot mode changed (CKCHG): the next line takes the new length. */
void sat_vdp2_clock(rl_saturn *m);
void sat_vdp2_stop(rl_saturn *m);
/** @brief Lines in the display area (TVMD VRESO). */
uint32_t sat_vdp2_vdisp(const rl_saturn *m);
/** @brief Dots in the display area of a line (TVMD HRESO). */
uint32_t sat_vdp2_hdisp(const rl_saturn *m);

/** @brief The slave's blanking request levels: V-blank-in at 6, H-blank-in at 2 (auto-vectors 0x43 and 0x41). */
void sat_slave_irl(rl_saturn *m, uint8_t bits, uint64_t now);
/** @brief SSHON completed at tick now: the slave restarts from its entry. */
void sat_slave_power(rl_saturn *m, bool on, uint64_t now);
/** @brief A write to SINIT (to_slave) or MINIT: an FRT input capture edge on the other CPU. */
void sat_frt_capture(rl_saturn *m, unsigned cpu, uint64_t now);
/** @brief A clock change at tick now: dot mode, slave and sound off, and with nmi an NMI to the master (CKCHG). */
void sat_clock_change(rl_saturn *m, bool to352, uint64_t now, bool nmi);
/** @brief NMIREQ: an NMI edge on the master. */
void sat_nmi(rl_saturn *m, uint64_t now);

#endif

/**
 * @file antic.h
 * @brief ANTIC (CO12296 NTSC, CO14887 PAL): the display list processor of
 * the Atari 400/800, XL, XE and XEGS computers and the 5200.
 *
 * Time is in machine cycles (one CPU cycle, two color clocks, 114 per line),
 * counted from reset; the same count every chip of this folder uses. An
 * access at cycle t sees the chip after it has run cycles 0 to t - 1, so
 * a machine whose CPU makes a bus access in its cycle n passes t = n.
 *
 * ANTIC fetches the display list, playfield, character and player/missile
 * data through the machine's read callback (the machine decides what ANTIC
 * sees: on the 130XE that is the ANTIC bank of PORTB), and refreshes DRAM.
 * Every such cycle halts the CPU (SALLY's HALT line, any CPU cycle), so the
 * machine asks rl_antic_cpu_after how far a run of CPU cycles reaches; WSYNC
 * holds RDY low to the start of horizontal blank, which stops the CPU at its
 * next read. Player/missile data goes straight to the attached GTIA, and
 * every cycle ANTIC runs it also runs GTIA for the same two color clocks,
 * so the two are always at the same cycle.
 *
 * Interrupts: DLI and VBI raise the NMI through the nmi callback at the cycle
 * the 6502 samples it; RESET key NMI (400/800 only) comes from
 * rl_antic_reset_key. The machine may also ask rl_antic_next_nmi for the
 * next NMI cycle, to bound a run of lifted code; the answer holds for the
 * present registers only, so the machine asks again after every
 * rl_antic_write (NMIEN, DMACTL, DLIST and VSCROL writes move it).
 *
 * Reentry: ANTIC's catch-up calls rl_gtia_playfield and rl_gtia_pm_dma,
 * which never call back into ANTIC; rl_gtia_catch_up catches ANTIC up first
 * and then only consumes what ANTIC sent, so the two never recurse. The bus
 * callbacks must not call into ANTIC or GTIA.
 */
#ifndef RELIFT_CHIPS_ANTIC_H
#define RELIFT_CHIPS_ANTIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief Machine cycles per line. */
#define RL_ANTIC_LINE 114u
/** @brief Lines per NTSC frame. */
#define RL_ANTIC_LINES_NTSC 262u
/** @brief Lines per PAL frame. */
#define RL_ANTIC_LINES_PAL 312u
/** @brief The cycle of the line at which WSYNC releases the CPU. */
#define RL_ANTIC_WSYNC_END 105u
/** @brief Write registers (address bits 0-3). */
enum rl_antic_wreg {
    RL_ANTIC_DMACTL = 0x0, RL_ANTIC_CHACTL = 0x1, RL_ANTIC_DLISTL = 0x2, RL_ANTIC_DLISTH = 0x3,
    RL_ANTIC_HSCROL = 0x4, RL_ANTIC_VSCROL = 0x5, RL_ANTIC_PMBASE = 0x7, RL_ANTIC_CHBASE = 0x9,
    RL_ANTIC_WSYNC = 0xA, RL_ANTIC_NMIEN = 0xE, RL_ANTIC_NMIRES = 0xF
};
/** @brief Read registers (address bits 0-3); the rest read the data bus. */
enum rl_antic_rreg {
    RL_ANTIC_VCOUNT = 0xB, RL_ANTIC_PENH = 0xC, RL_ANTIC_PENV = 0xD, RL_ANTIC_NMIST = 0xF
};
/** @brief NMIEN and NMIST bits. */
enum rl_antic_nmi_bits {
    RL_ANTIC_NMI_RESET = 1u << 5, RL_ANTIC_NMI_VBI = 1u << 6, RL_ANTIC_NMI_DLI = 1u << 7
};

/** @brief The TV standard: the lines per frame and the VBI line. */
typedef enum rl_atari_region { RL_ATARI_NTSC, RL_ATARI_PAL } rl_atari_region;

struct rl_gtia;

/** @brief What ANTIC needs from the machine. */
typedef struct rl_antic_bus {
    void *user;
    /** @brief A DMA read of addr at cycle, through ANTIC's view of memory; it must have no side effects. */
    uint8_t (*read)(void *user, uint16_t addr, uint64_t cycle);
    /** @brief The NMI line falls at cycle (the 6502 takes it after its current instruction). */
    void (*nmi)(void *user, uint64_t cycle);
} rl_antic_bus;

/** @brief What one line does: the DMA kind of each cycle and the line's display list result. */
typedef struct rl_antic_line {
    /** @brief Cycles that halt the CPU, bit x of word x / 64. */
    uint64_t halted[2];
    /** @brief The action of each cycle (internal codes). */
    uint8_t action[RL_ANTIC_LINE];
    /** @brief The playfield byte index each fetch or replay cycle handles. */
    uint8_t index[RL_ANTIC_LINE];
    /** @brief IR mode of the line (0 when blank), row within the mode line, first line of it. */
    uint8_t mode;
    uint8_t row;
    bool first;
    /** @brief DLI or VBI raised at cycle 8 of this line (RL_ANTIC_NMI_* bits). */
    uint8_t nmi;
    /** @brief Playfield geometry: first color clock of byte 0, color clocks per byte, display window. */
    uint8_t pf_start;
    uint8_t pf_bytes_cc;
    uint8_t win_start, win_end;
} rl_antic_line;

/** @brief Everything a save state holds. */
typedef struct rl_antic_state {
    /** @brief Machine cycles run since reset. */
    uint64_t cycle;
    rl_atari_region region;
    uint8_t dmactl, chactl, hscrol, vscrol, pmbase, chbase, nmien, nmist;
    uint16_t dlist;
    uint16_t memscan;
    uint8_t ir;
    /** @brief Row counter of the current mode line and the row it ends on. */
    uint8_t row;
    uint8_t end_row;
    /** @brief A new mode line starts on the next display line. */
    bool need_new;
    bool wait_vbl;
    /** @brief The previous mode line had vertical scroll on. */
    bool vs_prev;
    bool rnmi_pending;
    /** @brief The low byte of an LMS or jump address being fetched. */
    uint8_t lms_lo;
    /** @brief Bytes the memory scan counter advances at the end of this line. */
    uint8_t memscan_advance;
    uint8_t penh, penv;
    /** @brief The playfield line buffer (names in character modes, data in mapped modes). */
    uint8_t line_data[48];
    /** @brief This line's character data, one byte per name. */
    uint8_t char_data[48];
    /** @brief This line's plan. */
    rl_antic_line cur;
    /** @brief Frames completed since reset. */
    uint64_t frames;
} rl_antic_state;

/** @brief The device. */
typedef struct rl_antic {
    rl_antic_state s;
    rl_antic_bus bus;
    struct rl_gtia *gtia;
    /** @brief This line's playfield, one code per color clock: bits 0-2 the color (0 BAK, 1-4 PF0-PF3), bit 3 hires, bits 4-5 the hires half bits. */
    uint8_t codes[2 * RL_ANTIC_LINE];
} rl_antic;

/** @brief Power on in region with the bus and the GTIA that takes its playfield and P/M data. */
void rl_antic_reset(rl_antic *a, rl_atari_region region, const rl_antic_bus *bus, struct rl_gtia *gtia);
/** @brief Runs the chip up to cycle until (fetches, playfield output, interrupts). */
void rl_antic_catch_up(rl_antic *a, uint64_t until);
/**
 * @brief Catches up to cycle, then writes register addr (bits 0-3). Returns
 * how long the CPU's next read waits, as in a2600_tia_write: the read that
 * would happen at cycle + 1 happens at cycle + 1 + the return value. For
 * WSYNC that is cycle 104 of the line (the next line when written at cycle
 * 104 or later), or 105 when cycle + 1 is a DMA cycle; the halts inside the
 * wait are counted, and from there on the machine counts halts with
 * rl_antic_cpu_after as usual. 0 for every other register.
 */
uint32_t rl_antic_write(rl_antic *a, uint64_t cycle, uint8_t addr, uint8_t data);
/** @brief Catches up to cycle, then reads register addr (bits 0-3); bus is the value an open read returns. */
uint8_t rl_antic_read(rl_antic *a, uint64_t cycle, uint8_t addr, uint8_t bus);
/**
 * @brief The machine cycle at which a CPU that starts at cycle has run n of
 * its own cycles: every cycle ANTIC halts it is skipped. Catches up to
 * cycle only; later lines are predicted from the present registers and
 * memory (side-effect-free reads), so ask again after an ANTIC write.
 */
uint64_t rl_antic_cpu_after(rl_antic *a, uint64_t cycle, uint32_t n);
/** @brief The first cycle at or after cycle on which ANTIC does not halt the CPU. */
uint64_t rl_antic_cpu_free(rl_antic *a, uint64_t cycle);
/**
 * @brief The cycles in [from, to) on which ANTIC does not halt the CPU,
 * predicted as rl_antic_cpu_after predicts them (catches up to from only):
 * the answer is invalid after an ANTIC register write, so ask again.
 */
uint64_t rl_antic_cpu_count(rl_antic *a, uint64_t from, uint64_t to);
/**
 * @brief A cycle at or after cycle before which ANTIC raises no NMI with the
 * present registers: the next VBI exactly, the next display line's cycle 8
 * while DLIs are enabled (the machine asks again there), or UINT64_MAX.
 */
uint64_t rl_antic_next_nmi(rl_antic *a, uint64_t cycle);
/** @brief Catches up to cycle, then presses the RESET key (400/800: NMIST bit 5 and an NMI). */
void rl_antic_reset_key(rl_antic *a, uint64_t cycle);
/** @brief Catches up to cycle, then latches the light pen at the beam (PENH, PENV). */
void rl_antic_light_pen(rl_antic *a, uint64_t cycle);
/** @brief The line (0 at the first line of the frame) and the cycle within it at cycle. */
void rl_antic_beam(const rl_antic *a, uint64_t cycle, uint32_t *line, uint32_t *x);
/** @brief Machine cycles per second times den, and den, for region. */
uint64_t rl_atari_clock_hz_numerator(rl_atari_region region);
/** @brief The denominator of rl_atari_clock_hz_numerator. */
uint64_t rl_atari_clock_hz_denominator(rl_atari_region region);

#endif

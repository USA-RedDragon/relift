/**
 * @file machine.h
 * @brief The Mega-CD as one machine: the gate array, the graphics ASIC, the
 * PCM chip, the CDC, the CDD and the CD-DA DAC wired together, the main
 * 68000's side as a Genesis expansion (rl_md_expansion), and the sub 68000
 * on the shared multi-CPU core.
 *
 * Time. Both CPUs run on the shared timeline at whole ticks per cycle, so
 * both clocks are exact: with g = gcd(master_hz, 12500000), one master clock
 * (53.693175 MHz NTSC unless the config says otherwise) is
 * ticks_per_master = 12500000 / g ticks and one sub CPU clock is
 * sub_ratio = master_hz / g ticks (500000 and 2147727 at NTSC; the timeline
 * runs at 12500000 * master_hz / g ticks a second, 26.85 THz, so a 64-bit
 * tick lasts about 190 hours). The Genesis 68000's scheduler CPU runs at
 * main_ratio = 7 * ticks_per_master. Sub clock n starts at tick
 * n * sub_ratio, so master clock t is sub clock
 * floor(t * 12500000 / master_hz) for both the sub CPU and the devices. The
 * devices count sub CPU clocks and are lazy: segacd_machine_catch_up brings
 * them to a tick, and so does every access from either side and the
 * machine's own scheduler event. The expansion hooks take master clocks.
 *
 * The sub CPU. segacd_machine_add_sub registers a second 68000 descriptor
 * with rl_core_add_cpu; segacd_machine_attach gives it its own dispatch
 * table (rl_cpu_table_build, rl_dispatch_own), a context, a scheduler CPU at
 * sub_ratio ticks per clock, its own
 * interrupt lines (SEGACD_SUB_LINE) and the device that answers its address
 * space. Its lifted code reaches memory only through segacd_sub_read and
 * segacd_sub_write (the io_calls of its frontend); those order the accesses
 * other CPUs may observe (Word RAM, the memory mode, the comm flags and
 * words, the CDC ports) with rl_sched_order. sub_mem mirrors PRG-RAM as
 * big-endian bytes, the memory the 68000 layer reads stacked program
 * counters from.
 *
 * Interrupts. The gate's level goes to the sub context (irq_level) and to
 * the scheduler line of that level; the machine's interrupt hook takes it at
 * a sync point, acknowledges it at the gate and enters the autovector block
 * RL_M68K_ENTRY + 24 + level. The CDC (level 5), the CDD (level 4) and the
 * ASIC (level 1) raise their levels on a rising edge; the timer (level 3)
 * comes from the gate. While the gate holds the sub CPU (reset or bus
 * request) the hook waits at the sync point; a reset from the main side
 * restarts it at the reset entry block RL_M68K_ENTRY.
 *
 * The ASIC works on Word RAM itself (gate.word) as the devices advance:
 * each line reads its trace vector, map entries and stamp pixels and merges
 * its image pixels when its period ends, at the sub clock of that end, so a
 * write by either CPU lands before every line that ends after it and after
 * every line that ended before it. The hardware reads the dots of a line
 * through the line, so a write landing in the line in progress may be seen
 * up to 5 * (hdots - 1) clocks later than the hardware's read of that dot
 * (docs/coverage/segacd/notes.tsv).
 */
#ifndef RELIFT_SEGACD_MACHINE_H
#define RELIFT_SEGACD_MACHINE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <relift/ramcode.h>
#include <relift/sched.h>

#include "asic.h"
#include "cdc.h"
#include "cdd.h"
#include "cdda.h"
#include "core.h"
#include "gate.h"
#include "m68k.h"
#include "pcm.h"

struct md_cart;
struct rl_md_expansion;

/** @brief The NTSC master clock, the default timeline rate. */
#define SEGACD_MASTER_NTSC 53693175u
/** @brief Where the sub CPU's 24-bit address space sits in the scheduler's address map. */
#define SEGACD_SUB_SPACE (1ull << 32)
/** @brief Bytes of the sub CPU's address space. */
#define SEGACD_SUB_SPACE_SIZE (1ull << 24)
/** @brief The first scheduler line of the sub 68000; the main 68000 keeps lines 0 to 6. */
#define SEGACD_SUB_LINE_BASE 8u
/** @brief The scheduler line of sub interrupt level n (1 to 6). */
#define SEGACD_SUB_LINE(n) RL_M68K_LINE_AT(SEGACD_SUB_LINE_BASE, n)
/** @brief The scheduler line raised when the gate releases the sub CPU. */
#define SEGACD_SUB_RUN_LINE 15u
/** @brief Output frames per second of segacd_machine_audio_drain. */
#define SEGACD_MIX_RATE SEGACD_CDDA_RATE
#define SEGACD_PRG_TRACE_BYTES 0x6000u

typedef struct segacd_poll_tail {
    uint32_t address;
    uint16_t value;
    uint8_t lanes;
    uint8_t matches;
    bool wrote;
} segacd_poll_tail;

typedef struct segacd_cdd_trace {
    uint8_t flags[3][5];
    uint8_t active;
    int32_t sector;
} segacd_cdd_trace;

/** @brief What the machine needs from the console around it. */
typedef struct segacd_machine_config {
    /** @brief Passed to main_irq2. */
    void *user;
    /** @brief The main 68000's level 2 interrupt (segacd_gate_raise_main_irq2), or NULL. */
    void (*main_irq2)(void *user);
    /** @brief Timeline ticks per second; 0 means SEGACD_MASTER_NTSC. */
    uint32_t master_hz;
    const rl_rc_table *sub_code;
    uint32_t sub_code_end;
    uint32_t later_base, later_end;
    /** @brief Pass a pending Sub process exit status to the host machine. */
    void (*sub_exit)(void *user, int code);
    uint8_t *prg_trace;
    segacd_cdd_trace *cdd_trace;
    bool mode1_guard;
} segacd_machine_config;

/** @brief The machine. Large (about 1 MiB): allocate it. */
typedef struct segacd_machine {
    segacd_machine_config cfg;
    segacd_gate gate;
    segacd_asic asic;
    segacd_pcm pcm;
    segacd_cdc cdc;
    segacd_cdd cdd;
    segacd_cdda cdda;
    /** @brief The disc the drive reads (kept so the drive's pointer stays valid). */
    segacd_disc_ops disc;
    /** @brief Timeline ticks per master clock, per sub CPU clock and per Genesis 68000 clock (see Time above). */
    uint64_t ticks_per_master;
    uint32_t sub_ratio;
    uint32_t main_ratio;

    /** @brief The tick and sub clock the devices are at, and sub clocks toward the next gate divider tick. */
    uint64_t tick;
    uint64_t clock;
    uint32_t divider;
    /** @brief The CDC and CDD lines as last seen, for edges. */
    bool cdc_line;
    bool cdd_line;

    /** @brief The sub CPU: its memory view, hooks, scheduler records, thread and table. */
    uint8_t *sub_mem;
    rl_rc_view sub_code_view;
    rl_rc_mem *sub_code_mem;
    rl_rc_cpu *sub_code_cpu;
    rl_m68k_ints ints;
    rl_sched *sched;
    rl_sched_cpu *main_cpu;
    rl_sched_cpu *sub_cpu;
    struct rl_thread *sub_thread;
    rl_cpu_table sub_table;
    uint32_t sub_id;
    rl_device dev;
    rl_event event;
    /** @brief The main side reset the sub CPU; it restarts at its reset entry once released. */
    bool sub_reset_pending;
    /** @brief The tick the gate last released the sub CPU at. */
    uint64_t release_tick;
    bool sub_released;
    /** @brief The last word the sub CPU's bus carried. */
    uint16_t sub_open;
    /** @brief The sub thread's result once it ended (RL_OK or RL_PENDING). */
    int sub_rc;
    bool sub_entered;
    bool sub_done;
    uint8_t main_activity;
    uint8_t sub_activity;
    segacd_poll_tail main_poll;
    segacd_poll_tail sub_poll;

    /** @brief The mixer: output frames made, PCM samples taken, and the PCM sample held. */
    uint64_t mix_frames;
    uint64_t mix_pcm;
    segacd_pcm_sample mix_hold;
} segacd_machine;

/** @brief Clears the machine and wires the devices; no disc, sub CPU held. Allocates sub_mem. Returns 0 or -1. ints.opaque is m. */
int segacd_machine_init(segacd_machine *m, const segacd_machine_config *cfg);
uint8_t segacd_machine_poll_label(const segacd_machine *m, bool sub, const uint8_t *cart, uint32_t size,
                                  const rl_ctx *main_ctx);
/** @brief Frees what init and attach allocated. Call after rl_sched_destroy of the scheduler it was attached to. */
void segacd_machine_free(segacd_machine *m);
/** @brief Power on (reset false) or a console reset (true): every device and the timeline position. */
void segacd_machine_power(segacd_machine *m, bool reset);
/** @brief The main side's boot ROM, big-endian bytes, not copied. */
void segacd_machine_set_bios(segacd_machine *m, const uint8_t *bios, size_t size);
/** @brief Puts a disc in the drive (copied), or takes it out with NULL. */
void segacd_machine_insert_disc(segacd_machine *m, const segacd_disc_ops *disc);

/**
 * @brief Fills the hooks for md_bus_set_expansion. Pass the Genesis bus's cartridge: with a ROM
 * it boots in System Mode 1, with the CD window at $400000-$7FFFFF. A NULL or empty cartridge
 * selects the CD boot map (System Mode 2 with a disc), with the CD window at $000000-$3FFFFF.
 * Main accesses carry the master clock now.
 */
void segacd_machine_expansion(segacd_machine *m, struct rl_md_expansion *out, const struct md_cart *cart);

/** @brief Brings every device to timeline tick (nothing when the devices are there). */
void segacd_machine_catch_up(segacd_machine *m, uint64_t tick);
/** @brief The sub clock of timeline tick: floor(tick / sub_ratio). */
uint64_t segacd_machine_clock_of(const segacd_machine *m, uint64_t tick);
/** @brief The timeline tick of master clock master: master * ticks_per_master. */
uint64_t segacd_machine_tick_of_master(const segacd_machine *m, uint64_t master);
/**
 * @brief Fills cfg for the machine's scheduler: ordered mode and a slice of one millisecond of the timeline (the
 * default slice is about 39 nanoseconds at these tick rates). The caller adds the Genesis 68000 at main_ratio.
 */
void segacd_machine_sched_config(const segacd_machine *m, rl_sched_config *cfg);

/** @brief A sub CPU bus read of the word at addr with the byte lanes, at the devices' current time. */
uint16_t segacd_machine_sub_read(segacd_machine *m, uint32_t addr, bool upper, bool lower);
/** @brief A sub CPU bus write; false when the access must wait (2M Word RAM owned by the main side). */
bool segacd_machine_sub_write(segacd_machine *m, uint32_t addr, bool upper, bool lower, uint16_t data);

/**
 * @brief Mixes PCM and CD-DA into up to max stereo frames (left, right) at SEGACD_MIX_RATE: one frame per queued
 * CD-DA frame, each with the PCM sample of its time added (sample and hold) and saturated to 16 bits. Returns the
 * frames written.
 */
size_t segacd_machine_audio_drain(segacd_machine *m, int16_t *out, size_t max);

/** @brief Registers the sub CPU's descriptor (a 68000) after rl_core_init: its CPU id, or -1. */
int segacd_machine_add_sub(void);
/**
 * @brief Puts the sub CPU on scheduler s (made with segacd_machine_sched_config) next to main_cpu (the Genesis
 * 68000's scheduler CPU at main_ratio, or NULL): builds the dispatch table of id from units, allocates its thread, adds its scheduler CPU, its lines and
 * the device over its address space, and posts the device event. Returns 0, or -1.
 */
int segacd_machine_attach(segacd_machine *m, rl_sched *s, rl_sched_cpu *main_cpu, uint32_t id,
                          const rl_unit *const *units, uint32_t count);
/** @brief Spawns the sub CPU's fiber: it waits for the gate to release it, then runs from its reset entry. */
int segacd_machine_spawn(segacd_machine *m);

#endif

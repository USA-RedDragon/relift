/**
 * @file machine.h
 * @brief The Mega-CD as one machine: the gate array, the graphics ASIC, the
 * PCM chip, the CDC, the CDD and the CD-DA DAC wired together, the main
 * 68000's side as a Genesis expansion (rl_md_expansion), and the sub 68000
 * on the shared multi-CPU core.
 *
 * Time. The shared timeline counts master clocks (53.693175 MHz NTSC unless
 * the config says otherwise), the Genesis 68000 runs one clock per 7. The
 * devices count sub CPU clocks (12.5 MHz) derived exactly from the
 * timeline: tick t is sub clock floor(t * 12500000 / master_hz). They are
 * lazy: segacd_machine_catch_up brings them to a tick, and so does every
 * access from either side and the machine's own scheduler event.
 *
 * The sub CPU. segacd_machine_add_sub registers a second 68000 descriptor
 * with rl_core_add_cpu; segacd_machine_attach gives it its own dispatch
 * table (rl_cpu_table_build, rl_dispatch_own), a context, a scheduler CPU at
 * SEGACD_SUB_RATE / 2^SEGACD_SUB_RATE_SHIFT ticks per clock, its own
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
 * The ASIC renders from a byte copy of Word RAM taken when an operation
 * starts, and each finished line is copied back over the image area; Word
 * RAM writes to that area during an operation are lost.
 *
 * Limits: the 68000 layer's STOP sets the scheduler mask of the main
 * 68000's lines (RL_M68K_LINE), not SEGACD_SUB_LINE, so a lifted STOP on the
 * sub CPU would wait on the wrong lines; the sub CPU's lifted code must not
 * use rl_m68k_stop until the layer takes a per-context line base.
 */
#ifndef RELIFT_SEGACD_MACHINE_H
#define RELIFT_SEGACD_MACHINE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <relift/sched.h>

#include "asic.h"
#include "cdc.h"
#include "cdd.h"
#include "cdda.h"
#include "core.h"
#include "gate.h"
#include "m68k.h"
#include "pcm.h"

struct rl_md_expansion;

/** @brief The NTSC master clock, the default timeline rate. */
#define SEGACD_MASTER_NTSC 53693175u
/** @brief Where the sub CPU's 24-bit address space sits in the scheduler's address map. */
#define SEGACD_SUB_SPACE (1ull << 32)
/** @brief Bytes of the sub CPU's address space. */
#define SEGACD_SUB_SPACE_SIZE (1ull << 24)
/** @brief The scheduler line of sub interrupt level n (1 to 6); the main 68000 keeps lines 0 to 6. */
#define SEGACD_SUB_LINE(n) (8u + (uint32_t)(n) - 1u)
/** @brief The scheduler line raised when the gate releases the sub CPU. */
#define SEGACD_SUB_RUN_LINE 15u
/** @brief Ticks per sub clock, SEGACD_SUB_RATE / 2^SEGACD_SUB_RATE_SHIFT (4.296875 for 4.2954540 at NTSC). */
#define SEGACD_SUB_RATE 1100u
#define SEGACD_SUB_RATE_SHIFT 8u
/** @brief Output frames per second of segacd_machine_audio_drain. */
#define SEGACD_MIX_RATE SEGACD_CDDA_RATE

/** @brief What the machine needs from the console around it. */
typedef struct segacd_machine_config {
    /** @brief Passed to main_irq2. */
    void *user;
    /** @brief The main 68000's level 2 interrupt (segacd_gate_raise_main_irq2), or NULL. */
    void (*main_irq2)(void *user);
    /** @brief Timeline ticks per second; 0 means SEGACD_MASTER_NTSC. */
    uint32_t master_hz;
} segacd_machine_config;

/** @brief The machine. Large (about 1.3 MiB): allocate it. */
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
    /** @brief Word RAM as big-endian bytes for the ASIC while it renders. */
    uint8_t asic_wram[SEGACD_ASIC_WRAM_SIZE];
    /** @brief The byte range of asic_wram the running operation writes. */
    uint32_t asic_lo, asic_hi;

    /** @brief The tick and sub clock the devices are at, and sub clocks toward the next gate divider tick. */
    uint64_t tick;
    uint64_t clock;
    uint32_t divider;
    /** @brief The CDC and CDD lines as last seen, for edges. */
    bool cdc_line;
    bool cdd_line;

    /** @brief The sub CPU: its memory view, hooks, scheduler records, thread and table. */
    uint8_t *sub_mem;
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
    /** @brief The last word the sub CPU's bus carried. */
    uint16_t sub_open;
    /** @brief The sub thread's result once it ended (RL_OK or RL_PENDING). */
    int sub_rc;
    bool sub_done;

    /** @brief The mixer: output frames made, PCM samples taken, and the PCM sample held. */
    uint64_t mix_frames;
    uint64_t mix_pcm;
    segacd_pcm_sample mix_hold;
} segacd_machine;

/** @brief Clears the machine and wires the devices; no disc, sub CPU held. Allocates sub_mem. Returns 0 or -1. ints.opaque is m. */
int segacd_machine_init(segacd_machine *m, const segacd_machine_config *cfg);
/** @brief Frees what init and attach allocated. Call after rl_sched_destroy of the scheduler it was attached to. */
void segacd_machine_free(segacd_machine *m);
/** @brief Power on (reset false) or a console reset (true): every device and the timeline position. */
void segacd_machine_power(segacd_machine *m, bool reset);
/** @brief The main side's boot ROM, big-endian bytes, not copied. */
void segacd_machine_set_bios(segacd_machine *m, const uint8_t *bios, size_t size);
/** @brief Puts a disc in the drive (copied), or takes it out with NULL. */
void segacd_machine_insert_disc(segacd_machine *m, const segacd_disc_ops *disc);

/**
 * @brief Fills out with the expansion hooks a Genesis bus plugs in (md_bus_set_expansion); boot is true when no
 * cartridge is in the slot, so the Mega-CD answers $000000-$3FFFFF. Main accesses carry the master clock now.
 */
void segacd_machine_expansion(segacd_machine *m, struct rl_md_expansion *out, bool boot);

/** @brief Brings every device to timeline tick (nothing when the devices are there). */
void segacd_machine_catch_up(segacd_machine *m, uint64_t tick);
/** @brief The sub clock of timeline tick. */
uint64_t segacd_machine_clock_of(const segacd_machine *m, uint64_t tick);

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
 * @brief Puts the sub CPU on scheduler s (ordered mode) next to main_cpu (the Genesis 68000's scheduler CPU, or
 * NULL): builds the dispatch table of id from units, allocates its thread, adds its scheduler CPU, its lines and
 * the device over its address space, and posts the device event. Returns 0, or -1.
 */
int segacd_machine_attach(segacd_machine *m, rl_sched *s, rl_sched_cpu *main_cpu, uint32_t id,
                          const rl_unit *const *units, uint32_t count);
/** @brief Spawns the sub CPU's fiber: it waits for the gate to release it, then runs from its reset entry. */
int segacd_machine_spawn(segacd_machine *m);

/** @brief The sub CPU's device read: the rl_io_read of its lifted code. */
uint64_t segacd_sub_read(rl_ctx *c, uint8_t *mem, uint64_t addr, uint32_t size);
/** @brief The sub CPU's device write: the rl_io_write of its lifted code. */
void segacd_sub_write(rl_ctx *c, uint8_t *mem, uint64_t addr, uint32_t size, uint64_t value);

#endif

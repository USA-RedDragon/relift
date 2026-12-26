/**
 * @file ngprun.h
 * @brief The Neo Geo Pocket machine on the TLCS-900/H runtime layer: the
 * scheduler device and events, the interrupt sources and micro-DMA bus the
 * CPU layer reads, the BIOS replaced by C (boot state, the system call table
 * at 0xFFFE00 and the BIOS interrupt vectors), the frame loop with video,
 * audio through the core audio ring and the joypad through the core input
 * ports.
 *
 * No BIOS image is read or run. The BIOS area holds only the tables the
 * games read (the system call table at 0xFFFE00 and the interrupt vector
 * table at 0xFFFF00); every address they hold has a C function in the
 * dispatch table, so a call or interrupt into the BIOS runs C and never an
 * interpreter.
 */
#ifndef RELIFT_NGP_RUN_H
#define RELIFT_NGP_RUN_H

#include <relift/audio.h>
#include <relift/ports.h>
#include <relift/sched.h>
#include <relift/tlcs900h/abi.h>

#include "core.h"
#include "ngp.h"

/** @brief The address of system call n's C function: the system call table at 0xFFFE00 holds these. */
#define RL_NGP_SYSCALL(n) (0xFF1000u + 0x10u * (uint32_t)(n))
/** @brief The address of the BIOS's handler of interrupt vector 4k: the table at 0xFFFF00 holds these. */
#define RL_NGP_VECTOR(k) (0xFF2000u + 0x10u * (uint32_t)(k))
/** @brief The system call table. */
#define RL_NGP_SYSCALL_TABLE 0xFFFE00u
/** @brief The interrupt vector table. */
#define RL_NGP_VECTOR_TABLE 0xFFFF00u
/** @brief The number of system calls the table holds. */
#define RL_NGP_SYSCALLS 0x1Bu
/** @brief The first user interrupt vector in work RAM. */
#define RL_NGP_USER_VECTORS 0x6FB8u

/** @brief The documented system calls, by their number in the table (the SDK's VECT_ names). */
enum {
    RL_NGP_VECT_SHUTDOWN = 0x00,
    RL_NGP_VECT_CLOCKGEARSET = 0x01,
    RL_NGP_VECT_RTCGET = 0x02,
    RL_NGP_VECT_INTLVSET = 0x04,
    RL_NGP_VECT_SYSFONTSET = 0x05,
    RL_NGP_VECT_FLASHWRITE = 0x06,
    RL_NGP_VECT_FLASHALLERS = 0x07,
    RL_NGP_VECT_FLASHERS = 0x08,
    RL_NGP_VECT_ALARMSET = 0x09,
    RL_NGP_VECT_ALARMDOWNSET = 0x0B,
    RL_NGP_VECT_FLASHPROTECT = 0x0D,
    RL_NGP_VECT_GEMODESET = 0x0E,
    RL_NGP_VECT_COMINIT = 0x10,
    RL_NGP_VECT_COMSENDSTART = 0x11,
    RL_NGP_VECT_COMRECIVESTART = 0x12,
    RL_NGP_VECT_COMCREATEDATA = 0x13,
    RL_NGP_VECT_COMGETDATA = 0x14,
    RL_NGP_VECT_COMONRTS = 0x15,
    RL_NGP_VECT_COMOFFRTS = 0x16,
    RL_NGP_VECT_COMSENDSTATUS = 0x17,
    RL_NGP_VECT_COMRECIVESTATUS = 0x18,
    RL_NGP_VECT_COMCREATEBUFDATA = 0x19,
    RL_NGP_VECT_COMGETBUFDATA = 0x1A,
};

/** @brief The system work variables in work RAM (ngpcspec, the SDK's SYSTEM.INC). */
enum {
    RL_NGP_BATTERY = 0x6F80,
    RL_NGP_SYS_LEVER = 0x6F82,
    RL_NGP_USER_BOOT = 0x6F84,
    RL_NGP_USER_SHUTDOWN = 0x6F85,
    RL_NGP_USER_ANSWER = 0x6F86,
    RL_NGP_LANGUAGE = 0x6F87,
    RL_NGP_OS_VERSION = 0x6F91,
};

/** @brief SYS_SUCCESS and SYS_FAILURE: what a system call leaves in RA3. */
#define RL_NGP_SYS_SUCCESS 0x00u
#define RL_NGP_SYS_FAILURE 0xFFu

/** @brief What the BIOS in C keeps between calls. */
typedef struct rl_ngp_bios {
    /** @brief Calls made of each number, and the last one. */
    uint32_t calls[RL_NGP_SYSCALLS];
    uint8_t last;
    /** @brief The game alarm and the power-on alarm: day, hour, minute (BCD), and whether each is set. */
    uint8_t alarm[3], alarm_down[3];
    bool alarm_on, alarm_down_on;
    /** @brief VECT_SHUTDOWN was called. */
    bool shutdown;
    /** @brief Interrupts the BIOS forwarded to a user vector, and those it returned from with no user vector set. */
    uint32_t forwarded, unset;
} rl_ngp_bios;

/** @brief The settings of rl_ngp_init past the machine's. */
typedef struct rl_ngp_options {
    /** @brief The language at 0x6F87: 0 Japanese, 1 English. */
    uint8_t language;
    /** @brief Open an audio output on the core's backend and write every frame's samples to it. */
    bool audio;
    /** @brief Declare the joypad's ports and read the buttons from the core's input ports at each frame. */
    bool ports;
} rl_ngp_options;

struct rl_ngp;
/**
 * @brief Called with the edge picture at the next instruction or repeat-round sync, or while the CPU
 * is idle in HALT. Return true to end the run. An overlap or missing final sync fails the run.
 */
typedef bool rl_ngp_frame_fn(struct rl_ngp *h, uint64_t frame);
/** @brief Called with each run of output samples as the frame edge drains them, before the audio output gets them. */
typedef void rl_ngp_audio_fn(struct rl_ngp *h, const ngp_t6w28_sample *s, size_t n);

/** @brief The running console. */
typedef struct rl_ngp {
    ngp m;
    uint8_t *mem;
    rl_sched *sched;
    rl_sched_cpu *cpu;
    struct rl_thread *thread;
    rl_ctx *ctx;
    rl_device dev;
    rl_event ev;
    rl_tlcs900h_ints ints;
    rl_ngp_bios bios;
    rl_audio_out *audio;
    rl_control_ref controls[8];
    bool ports;
    bool stop;
    uint64_t audio_frames;
    /** @brief Interrupts taken between the rounds of a repeat (REP 1), where ares takes none (check/oracle/ares/ngp/README.md). */
    uint64_t repeat_irqs;
    /**
     * @brief Frame number plus one awaiting a CPU boundary, or zero. Never overwrite its picture
     * with another frame before the callback.
     */
    uint64_t frame_due;
    bool frame_overlap;
    /** @brief The change count of the modified flash blocks at the last save or load (ngpsave.c). */
    uint64_t saved_changes;
    uint32_t picture[NGP_KGE_WIDTH * NGP_KGE_HEIGHT];
    rl_ngp_frame_fn *on_frame;
    void *user;
    rl_ngp_audio_fn *on_audio;
} rl_ngp;

/** @brief The guest descriptor for rl_core_init with rl_tlcs900h_cpu(). */
const rl_guest_desc *rl_ngp_guest(void);

/**
 * @brief Powers the console on with the BIOS in C: the machine, the
 * scheduler with the CPU at its clock gear, the thread bound to it, the BIOS
 * tables and their dispatch slots, and the boot state the BIOS leaves for the
 * cartridge. Call after rl_core_init and the lifted units are registered.
 * Returns 0, or -1 (out of memory, a bad image, the dispatch table refused).
 */
int rl_ngp_init(rl_ngp *h, const ngp_config *cfg, const rl_ngp_options *opt);
/** @brief Runs the cartridge from its entry until on_frame ends it, the game shuts down or a stop. Returns rl_tlcs900h_run's result. */
int rl_ngp_run(rl_ngp *h);
/** @brief Frees the scheduler, the thread, the memory window and the audio output. */
void rl_ngp_free(rl_ngp *h);

/** @brief Installs the BIOS in C: the tables in h->mem, the dispatch slots of their addresses. Returns 0 or -1. */
int rl_ngp_bios_install(rl_ngp *h);
/** @brief Sets the state the BIOS leaves at the cartridge's entry: registers, IFF, I/O, video, palettes and system work. */
void rl_ngp_bios_boot(rl_ngp *h, uint8_t language);
/** @brief Runs system call n with the bank 3 registers as its arguments, as the C function in the table does (no return pop). */
void rl_ngp_syscall(rl_ngp *h, rl_ctx *c, unsigned n);
/** @brief The console of the context's thread (the one rl_ngp_init bound), or NULL. */
rl_ngp *rl_ngp_of(rl_ctx *c);
/**
 * @brief The tick at which byte i of a device access at addr reaches the bus, for an access whose first bus cycle
 * ends at now: each later bus cycle of the page's width adds its wait, as ares's bus does (a word on the 8-bit I/O
 * page writes its high byte one wait after the low one).
 */
uint64_t rl_ngp_byte_time(const rl_ngp *h, uint32_t addr, uint32_t i, uint64_t now);

#endif

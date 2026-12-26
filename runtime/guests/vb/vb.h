/**
 * @file vb.h
 * @brief The Virtual Boy machine for lifted V810 code: the address map, the
 * hardware control registers (game pad, timer, wait control), the VIP's
 * interrupt and status registers with a fixed 50 Hz frame schedule, the VSU
 * (vsu.h, run up to the tick of each access and each frame start) and the run
 * loop on the device scheduler at 20 MHz.
 *
 * The guest window at mem is 128 MiB: VIP memory at 0, work RAM at
 * 0x05000000, cartridge RAM at 0x06000000 and the ROM, repeated through its
 * 16 MiB window, at 0x07000000. The CPU ignores address bits 27 to 31, so a
 * device access masks them off; only the window's plain memory (VIP memory
 * below 0x40000, work RAM's first 64 KiB, the ROM for reads) is read and
 * written by lifted code without a call (vb_io_map in guests/vb/analyze has
 * the same ranges).
 *
 * The VIP draws nothing yet: its registers hold what is written, and the frame
 * schedule (VB_FRAME_CYCLES per frame; FRAMESTART and GAMESTART at its start,
 * LFBEND, XPEND and RFBEND at fixed points in it) is a stand-in, not the
 * console's timing, enough for a program that waits on those flags.
 * Sources: Planet Virtual Boy's Sacred Tech Scroll and the NEC V810 user's
 * manual, facts only.
 */
#ifndef RELIFT_VB_H
#define RELIFT_VB_H

#include <relift/sched.h>
#include <relift/v810/abi.h>

#include <stdbool.h>
#include <stdint.h>

#include "core.h"
#include "v810.h"
#include "vsu.h"

/** @brief CPU clocks per second. */
#define VB_HZ 20000000u
/** @brief Bytes of the guest window. */
#define VB_WINDOW 0x08000000u
/** @brief The address bits the CPU decodes. */
#define VB_ADDR_MASK 0x07FFFFFFu
/** @brief Work RAM. */
#define VB_WRAM 0x05000000u
/** @brief Work RAM size. */
#define VB_WRAM_SIZE 0x10000u
/** @brief Cartridge RAM. */
#define VB_SRAM 0x06000000u
/** @brief Cartridge RAM size: 64 KiB for every cartridge, mirrored through
 * its 16 MiB window (vbsave.h says why). */
#define VB_SRAM_SIZE 0x10000u
/** @brief The ROM window. */
#define VB_ROM 0x07000000u
/** @brief The ROM window size. */
#define VB_ROM_WINDOW 0x01000000u
/** @brief VIP memory the lifted code reaches directly. */
#define VB_VRAM_SIZE 0x40000u
/** @brief The VIP registers. */
#define VB_VIP_REGS 0x0005F800u
/** @brief The hardware control registers. */
#define VB_HW 0x02000000u
/** @brief The reset address. */
#define VB_RESET 0xFFFFFFF0u
/** @brief The NVC's PIR. */
#define VB_PIR 0x5346u

/** @brief CPU clocks per frame of the stand-in schedule: 50 Hz. */
#define VB_FRAME_CYCLES 400000u
/** @brief Clocks into a frame at which LFBEND is raised. */
#define VB_LFB_CYCLES 60000u
/** @brief Clocks into a frame at which the drawing started at its start ends (XPEND). */
#define VB_XP_CYCLES 100000u
/** @brief Clocks into a frame at which RFBEND is raised. */
#define VB_RFB_CYCLES 120000u

/** @brief Interrupt levels of the sources. */
#define VB_LEVEL_PAD 0
#define VB_LEVEL_TIMER 1
#define VB_LEVEL_CART 2
#define VB_LEVEL_LINK 3
#define VB_LEVEL_VIP 4

/** @brief VIP interrupt bits (INTPND, INTENB, INTCLR). */
#define VB_VIP_LFBEND 0x0002u
#define VB_VIP_RFBEND 0x0004u
#define VB_VIP_GAMESTART 0x0008u
#define VB_VIP_FRAMESTART 0x0010u
#define VB_VIP_XPEND 0x4000u

/** @brief VIP register offsets from VB_VIP_REGS. */
#define VB_VIP_INTPND 0x00u
#define VB_VIP_INTENB 0x02u
#define VB_VIP_INTCLR 0x04u
#define VB_VIP_DPSTTS 0x20u
#define VB_VIP_DPCTRL 0x22u
#define VB_VIP_FRMCYC 0x2Eu
#define VB_VIP_XPSTTS 0x40u
#define VB_VIP_XPCTRL 0x42u
#define VB_VIP_VER 0x44u

/** @brief Hardware control register offsets from VB_HW (byte registers 4 bytes apart). */
#define VB_HW_CCR 0x00u
#define VB_HW_CCSR 0x04u
#define VB_HW_CDTR 0x08u
#define VB_HW_CDRR 0x0Cu
#define VB_HW_SDLR 0x10u
#define VB_HW_SDHR 0x14u
#define VB_HW_TLR 0x18u
#define VB_HW_THR 0x1Cu
#define VB_HW_TCR 0x20u
#define VB_HW_WCR 0x24u
#define VB_HW_SCR 0x28u

/** @brief TCR bits. A write clears ZSTAT when it sets ZCLR or leaves INT
 * clear (the second as Mednafen 1.32.1 does, measured with
 * check/oracle/mednafen; the Sacred Tech Scroll has ZSTAT held until ZCLR). */
#define VB_TCR_ENABLE 0x01u
#define VB_TCR_ZSTAT 0x02u
#define VB_TCR_ZCLR 0x04u
#define VB_TCR_INT 0x08u
#define VB_TCR_FAST 0x10u

/** @brief Timer clocks per count: 100 us, or 20 us with VB_TCR_FAST. */
#define VB_TIMER_SLOW 2000u
#define VB_TIMER_FAST 400u

/** @brief The machine. */
typedef struct rl_vb {
    /** @brief The guest window, VB_WINDOW bytes. */
    uint8_t *mem;
    /** @brief The scheduler, its CPU, the thread and its context. */
    rl_sched *sched;
    rl_sched_cpu *cpu;
    struct rl_thread *thread;
    rl_ctx *ctx;
    /** @brief The device of everything that is not plain memory. */
    rl_device dev;
    /** @brief The interrupt sources the CPU layer reads. */
    rl_v810_ints ints;
    /** @brief The VIP's frame event and the timer's zero event. */
    rl_event vip_ev, timer_ev;
    /** @brief The VIP registers, by halfword. */
    uint16_t vip[0x40];
    /** @brief The phase of the frame schedule (0 frame start, 1 LFBEND, 2 XPEND, 3 RFBEND) and its frame start tick. */
    unsigned phase;
    uint64_t frame_tick;
    /** @brief Frames since GAMESTART. */
    unsigned game_frames;
    /** @brief Drawing started at this frame's start. */
    bool xp_busy;
    /** @brief The timer: reload value, the count while stopped, TCR, and the tick of its next zero while it runs. */
    uint16_t timer_reload, timer_count;
    uint8_t tcr;
    uint64_t timer_next;
    /** @brief The other hardware registers as written (link port, WCR, SCR) and the pad bits. */
    uint8_t ccr, ccsr, cdtr, cdrr, wcr, scr;
    uint16_t pad;
    /** @brief The CPU's instruction cache model (its tags and valid bits). */
    rl_v810_icache icache;
    /** @brief The sound unit and the tick it has run to. */
    vb_vsu vsu;
    uint64_t vsu_tick;
    /** @brief Frames started, timer zeros, interrupts entered by level. */
    uint64_t frames, timer_zeros, irqs[16];
    /** @brief Runs at each VSU write with its tick of the 5 MHz base clock since power on, when set. */
    void (*on_vsu_write)(struct rl_vb *h, uint64_t tick, uint32_t off, uint8_t v);
    /** @brief Runs as the CPU enters each interrupt, with its level and the CPU clock then, when set. */
    void (*on_irq)(struct rl_vb *h, unsigned level, uint64_t clock);
    /** @brief Runs at each frame start once the sound unit has caught up, with user. */
    void (*on_frame)(struct rl_vb *h);
    void *user;
    /** @brief Cartridge RAM writes that changed a byte since power on, the count at the last load or save,
     * and whether a save file was loaded or written. */
    uint64_t sram_writes, sram_saved;
    bool sram_loaded;
    /** @brief Stop at the start of this frame (0: never), and the stop request. */
    uint64_t stop_frames;
    bool stop;
} rl_vb;

/** @brief The guest descriptor for rl_core_init. */
RL_RUNTIME_API const rl_guest_desc *rl_vb_guest(void);

/**
 * @brief Sets up h for the ROM image (a power of two, 1 KiB to 16 MiB): the
 * window, the scheduler, the thread bound to the V810 layer, the device and
 * the frame schedule, and the CPU's reset state. Call after rl_core_init with
 * rl_vb_guest() and rl_v810_cpu() and the code's registration. Returns 0 or -1.
 */
RL_RUNTIME_API int rl_vb_init(rl_vb *h, const uint8_t *rom, size_t len);
/** @brief Runs from the reset address until a stop (RL_PENDING) or the code returns. */
RL_RUNTIME_API int rl_vb_run(rl_vb *h);
/** @brief Frees what rl_vb_init made. */
RL_RUNTIME_API void rl_vb_free(rl_vb *h);
/** @brief The machine of the thread of c, or NULL. */
RL_RUNTIME_API rl_vb *rl_vb_of(rl_ctx *c);

/**
 * @brief Registers the units of the lifted code for dispatch over the code
 * windows of the machine (the ROM, its mirror at the top of the space, work
 * RAM and the entry blocks). Call after rl_core_init, before rl_vb_init.
 */
RL_RUNTIME_API int rl_vb_register(const rl_unit *const *units, uint32_t count);

/** @brief A device read of the machine at addr (any mirror) at tick now: what the CPU's access would see. */
RL_RUNTIME_API uint32_t rl_vb_read(rl_vb *h, uint32_t addr, unsigned size, uint64_t now);
/** @brief A device write. */
RL_RUNTIME_API void rl_vb_write(rl_vb *h, uint32_t addr, unsigned size, uint32_t value, uint64_t now);
/** @brief Runs the sound unit up to tick now. */
RL_RUNTIME_API void rl_vb_sound_sync(rl_vb *h, uint64_t now);
/** @brief The highest interrupt level requested, or -1. */
RL_RUNTIME_API int rl_vb_level(const rl_vb *h);

#endif

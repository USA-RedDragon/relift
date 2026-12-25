/**
 * @file machine.h
 * @brief The PC-98 machine core without the CPU: five fixed machine
 * profiles, the memory map, the I/O port dispatch to the core devices
 * (pic.h, pit.h, beeper.h, dma.h, ppi.h, kbd.h, rtc.h) and the interrupt
 * wiring, after neetan's machine_98 (BSD-3-Clause, see NOTICE-neetan).
 *
 * Time is nanoseconds since reset, monotonic. The CPU runtime makes bus
 * accesses at the time it has reached; rl_pc98_next_event bounds a run of
 * lifted code (the next timer output change or keyboard byte), and
 * rl_pc98_irq_pending says whether an interrupt waits for the CPU.
 *
 * Memory map (CPU view, 20-bit part; A20 and the address mask apply first):
 *   00000-9FFFF  main RAM (640 KiB)
 *   A0000-A1FFF  text VRAM, character codes (16-bit cells)
 *   A2000-A3FFF  text VRAM, attributes
 *   A4000-A7FFF  open bus (the CG window at A4000 is a video-stage hook)
 *   A8000-BFFFF  graphics planes B, R, G of the access page (96 KiB a page)
 *   C0000-DFFFF  open bus (sound ROM, HD BIOS, EMS windows are hooks)
 *   E0000-E7FFF  graphics plane E where the profile has it and it is on
 *   E8000-FFFFF  BIOS ROM (96 KiB, FFh until a ROM is supplied), writes dropped
 *   100000-      extended RAM at its offset (profiles with it), else open bus;
 *                the 9801vx also answers its BIOS ROM at EE8000 and FE8000
 * Open bus reads FFh and drops writes. With A20 masked (port F2h/F6h) bit
 * 20 of every address is cleared. Reads and writes are byte-wide; the CPU
 * runtime composes words.
 */
#ifndef RELIFT_PC98_MACHINE_H
#define RELIFT_PC98_MACHINE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "beeper.h"
#include "dma.h"
#include "kbd.h"
#include "pic.h"
#include "pit.h"
#include "ppi.h"
#include "rtc.h"

/** @brief The idealised machines. */
typedef enum rl_pc98_profile {
    RL_PC98_9801F,
    RL_PC98_9801VM,
    RL_PC98_9801VX,
    RL_PC98_9801RA,
    RL_PC98_9821AP,
    RL_PC98_PROFILES
} rl_pc98_profile;

/** @brief What differs between the profiles. */
typedef struct rl_pc98_profile_info {
    const char *name;
    /** @brief The CPU address mask: FFFFFh, FFFFFFh or FFFFFFFFh. */
    uint32_t address_mask;
    /** @brief PIT clock in Hz (2457600 on the 5/10 MHz lineage, 1996800 on the 8 MHz one). */
    uint32_t pit_hz;
    bool lineage_8mhz;
    /** @brief DMA page register bits: 0Fh on 8086/V30, FFh on later CPUs. */
    uint8_t dma_page_mask;
    bool ext_dma_pages;
    /** @brief Port F6h switches A20 and NMI (386 and later); F2h opens A20 on every profile. */
    bool a20_nmi_port;
    bool grcg, egc, pegc;
    /** @brief The profile has graphics plane E (the 16-colour analog board). */
    bool eplane;
    /** @brief The BIOS ROM also answers at EE8000 and FE8000. */
    bool high_bios_image;
    /** @brief Extended RAM above 1 MiB, bytes. */
    uint32_t ext_ram_bytes;
    /** @brief DIP switch 2 as read at port 31h. */
    uint8_t dip2;
    /** @brief The CPU is a V30 (port B bit 1 starts set). */
    bool v30;
    bool graphics_ext;
} rl_pc98_profile_info;

/** @brief The profile table entry. */
const rl_pc98_profile_info *rl_pc98_profile_get(rl_pc98_profile p);

/** @brief Bytes of main RAM, text VRAM, one graphics page, one E plane page, BIOS ROM. */
enum {
    RL_PC98_RAM_SIZE = 0xA0000,
    RL_PC98_TEXT_SIZE = 0x4000,
    RL_PC98_GFX_PAGE = 0x18000,
    RL_PC98_EPLANE_PAGE = 0x8000,
    RL_PC98_ROM_SIZE = 0x18000
};

/** @brief The machine. */
typedef struct rl_pc98_machine {
    rl_pc98_profile profile;
    const rl_pc98_profile_info *info;
    uint8_t ram[RL_PC98_RAM_SIZE];
    uint8_t text[RL_PC98_TEXT_SIZE];
    uint8_t gfx[2][RL_PC98_GFX_PAGE];
    uint8_t eplane[2][RL_PC98_EPLANE_PAGE];
    uint8_t rom[RL_PC98_ROM_SIZE];
    /** @brief Extended RAM, owned by the caller; ext_size bytes. */
    uint8_t *ext_ram;
    size_t ext_size;
    /** @brief Set by the video stage: graphics access page (port A6h) and the E plane enable. */
    unsigned gfx_access_page;
    bool eplane_enabled;
    bool a20_on, nmi_enabled;
    uint8_t rtc_latch22;
    rl_pc98_pic pic;
    rl_pc98_pit pit;
    rl_pc98_beeper beeper;
    rl_pc98_dma dma;
    rl_pc98_ppi ppi;
    rl_pc98_kbd kbd;
    rl_pc98_rtc rtc;
    /** @brief Host clock for the calendar, Unix seconds; the caller keeps it current. */
    int64_t host_unix;
    uint64_t now_ns;
} rl_pc98_machine;

/**
 * @brief Powers on as profile with ext_ram (ext_size bytes, at most the profile's amount; NULL for none).
 * Returns false when ext_size exceeds the profile's extended RAM.
 */
bool rl_pc98_power_on(rl_pc98_machine *m, rl_pc98_profile profile, uint8_t *ext_ram, size_t ext_size);
/** @brief Installs a BIOS ROM image of up to RL_PC98_ROM_SIZE bytes, the last bytes of the window. */
void rl_pc98_set_rom(rl_pc98_machine *m, const uint8_t *rom, size_t size);
/** @brief Runs every device up to ns. */
void rl_pc98_run_to(rl_pc98_machine *m, uint64_t ns);
/** @brief A memory read as the CPU sees it. */
uint8_t rl_pc98_mem_read(const rl_pc98_machine *m, uint32_t addr);
/** @brief A memory write as the CPU sees it. */
void rl_pc98_mem_write(rl_pc98_machine *m, uint32_t addr, uint8_t v);
/** @brief An I/O read at ns; unclaimed ports (video, sound, disk, serial and others) read FFh. */
uint8_t rl_pc98_io_read(rl_pc98_machine *m, uint16_t port, uint64_t ns);
/** @brief An I/O write at ns; unclaimed ports are dropped. */
void rl_pc98_io_write(rl_pc98_machine *m, uint16_t port, uint8_t v, uint64_t ns);
/** @brief Whether the master PIC asserts INT at ns. */
bool rl_pc98_irq_pending(rl_pc98_machine *m, uint64_t ns);
/** @brief The CPU's interrupt acknowledge at ns: the vector. */
uint8_t rl_pc98_acknowledge(rl_pc98_machine *m, uint64_t ns);
/** @brief The first ns after the time run to at which a device output may change, or UINT64_MAX. */
uint64_t rl_pc98_next_event(rl_pc98_machine *m);
/** @brief The speaker as n 16-bit samples at rate Hz from start_ns (see beeper.h). */
void rl_pc98_beeper_samples(const rl_pc98_machine *m, int16_t *out, size_t n, uint32_t rate, uint64_t start_ns);
/** @brief Whether port is one the core devices own (the dispatch table, for tests and the CPU runtime). */
bool rl_pc98_port_is_core(const rl_pc98_machine *m, uint16_t port);

#endif

/**
 * @file machine.h
 * @brief The PC Engine's 21-bit physical bus: the HuCard in banks $00-$7F
 * (8 KiB banks, sizes that are not a power of two mirrored as the
 * guests/pce formats crate's Card::bank_for lays them out, the SF2 mapper's
 * window register at $001FF0-$001FF3), work RAM in banks $F8-$FB (8 KiB
 * mirrored, or 32 KiB on the SuperGrafx), and the I/O bank $FF: VDC
 * $0000 (on the SuperGrafx the HuC6202 page: VDC 0, VPC, VDC 1, see
 * vpc.h), VCE $0400, PSG $0800, timer $0C00, joypad $1000, interrupt
 * controller $1400, CD $1800 (absent: open bus). Every access takes the
 * master clock it happens at and catches the devices up first.
 *
 * Unmapped banks read 0xFF. The PSG, timer, joypad and interrupt pages
 * latch the last byte written to $0800-$17FF (the I/O buffer); reads of
 * write-only or unused bits there return it.
 */
#ifndef RELIFT_PCE_MACHINE_H
#define RELIFT_PCE_MACHINE_H

#include <stddef.h>
#include <stdint.h>

#include "hucio.h"
#include "psg.h"
#include "video.h"
#include "vpc.h"

/** @brief The HuCard mapper. */
typedef enum pce_mapper { PCE_MAPPER_PLAIN, PCE_MAPPER_SF2 } pce_mapper;

/** @brief The console model (the guests/pce formats crate's System). */
typedef enum pce_system { PCE_SYSTEM_PCE, PCE_SYSTEM_SUPERGRAFX } pce_system;

/** @brief The console: cartridge, RAM and devices. */
typedef struct pce_machine {
    const uint8_t *rom;
    /** @brief ROM size in 8 KiB banks. */
    size_t rom_banks;
    pce_mapper mapper;
    pce_system system;
    uint8_t sf2_window;
    /** @brief Work RAM; ram_size is 0x2000, or 0x8000 on the SuperGrafx. */
    uint8_t ram[0x8000];
    uint32_t ram_size;
    uint8_t io_buffer;
    /** @brief The disable bits of $1402 (PCE_IRQ_*). */
    uint8_t irq_disable;
    /** @brief The IRQ2 input (CD); 0 on a HuCard system. */
    uint8_t irq2_line;
    /** @brief CPU cycles the last access stalled (VDC and VCE penalty cycles). */
    uint32_t stall;
    pce_vdc vdc0;
    /** @brief The SuperGrafx's second VDC and the VPC; idle on a PC Engine. */
    pce_vdc vdc1;
    pce_vpc vpc;
    pce_video video;
    pce_psg psg;
    pce_timer timer;
    pce_pad pad;
} pce_machine;

/** @brief Powers system on with rom (banks 8 KiB banks) on mapper and audio at rate. */
void pce_machine_power(pce_machine *m, const uint8_t *rom, size_t banks, pce_mapper mapper, pce_system system,
                       uint32_t rate);
/** @brief pce_machine_power for a PC Engine. */
void pce_machine_reset(pce_machine *m, const uint8_t *rom, size_t banks, pce_mapper mapper, uint32_t rate);
/** @brief The ROM bank that CPU bank logical ($00-$7F) shows. */
size_t pce_rom_bank(const pce_machine *m, uint8_t logical);
/** @brief Brings every device up to master clock now. */
void pce_machine_run(pce_machine *m, uint64_t now);
/** @brief Reads physical address addr (21 bits) at master clock now. */
uint8_t pce_read(pce_machine *m, uint64_t now, uint32_t addr);
/** @brief Writes physical address addr at master clock now. */
void pce_write(pce_machine *m, uint64_t now, uint32_t addr, uint8_t data);
/** @brief ST0, ST1, ST2 (port 0, 1, 2): writes VDC port 0, 2 or 3. */
void pce_store(pce_machine *m, uint64_t now, uint8_t port, uint8_t data);
/**
 * @brief The interrupts pending for rl_huc6280_attach as RL_MOS6502_PEND_*
 * bits (TIMER, IRQ for IRQ1, IRQ2), after the disable register.
 */
uint8_t pce_pending(pce_machine *m, uint64_t now);
/** @brief The earliest master clock at which an interrupt line can rise (bound for lifted code). */
uint64_t pce_next_event(const pce_machine *m);

#endif

/**
 * @file machine.h
 * @brief The NES and Famicom machine around the 2A03: the CPU address space
 * with its open bus, the 2 KiB of work RAM, the picture unit (ppu.h), the
 * sound unit (apu.h) and the cartridge (cart.h).
 *
 * The CPU address space is 2 KiB of RAM at 0x0000 mirrored to 0x1FFF, the
 * picture unit's eight registers at 0x2000 mirrored to 0x3FFF, the sound unit
 * and the I/O ports at 0x4000 to 0x4017, the unused test registers 0x4018 to
 * 0x401F (open bus: the cartridge sees them) and the cartridge from 0x4020.
 *
 * Time is in CPU cycles counted from power: m->cycle is the number of cycles
 * completed, an access happens at that cycle and then the cycle is spent, as
 * in ares (CPU::read and CPU::write). Both units are run to the access's
 * cycle before it touches them. A CPU read first runs any pending OAM or DMC
 * DMA (rl_nes_machine_read), which halts the CPU and steals cycles as ares's
 * CPU::dma does, including its dummy reads and its skipping of them for
 * 0x4016 and 0x4017. Open bus is the last value on the data bus:
 * every read but 0x4015's and every write sets it.
 */
#ifndef RELIFT_NES_MACHINE_H
#define RELIFT_NES_MACHINE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "apu.h"
#include "cart.h"
#include "ppu.h"

/** @brief Which console. */
typedef enum rl_nes_region { RL_NES_NTSC = 0, RL_NES_PAL = 1, RL_NES_DENDY = 2 } rl_nes_region;

/** @brief Buttons of a standard controller, as bits of the held mask. */
enum {
    RL_NES_PAD_A = 0x01,
    RL_NES_PAD_B = 0x02,
    RL_NES_PAD_SELECT = 0x04,
    RL_NES_PAD_START = 0x08,
    RL_NES_PAD_UP = 0x10,
    RL_NES_PAD_DOWN = 0x20,
    RL_NES_PAD_LEFT = 0x40,
    RL_NES_PAD_RIGHT = 0x80
};

/**
 * @brief A standard controller: the held buttons, the latch and shift state.
 * Pressing both directions of an axis at once is resolved as ares does: the
 * first sample shows both, later ones swap the pair once.
 */
typedef struct rl_nes_pad {
    uint8_t held;
    uint8_t latched, counter, y_hold, up, down, x_hold, left, right;
    uint8_t a, b, select, start;
} rl_nes_pad;

/** @brief The machine's state. The cartridge is borrowed. */
typedef struct rl_nes_machine {
    rl_nes_ppu ppu;
    rl_nes_apu apu;
    uint8_t wram[2048];
    /** @brief Where the 2 KiB of work RAM is read and written: wram, or the lifted program's own window (cpu.h). */
    uint8_t *ram;
    rl_nes_cart *cart;
    uint8_t region;
    uint8_t open_bus;
    uint8_t odd_cycle;
    /** @brief A write to 0x4014 started an OAM DMA that the next CPU read begins, and the page it copies. */
    uint8_t oam_dma_pending, oam_dma_page;
    rl_nes_pad pad[2];
    uint64_t cycle;
} rl_nes_machine;

/** @brief Powers the console on for region with no cartridge and no sinks (set them after): work RAM 0xFF, both units powered, everything else cleared. */
void rl_nes_machine_init(rl_nes_machine *m, rl_nes_region region);
/** @brief Plugs in a cartridge (or NULL) and powers it. */
void rl_nes_machine_set_cart(rl_nes_machine *m, rl_nes_cart *cart);
/** @brief The reset button: both units and the board are reset, work RAM and the cycle count stay. */
void rl_nes_machine_reset(rl_nes_machine *m);
/** @brief Spends one CPU cycle. */
void rl_nes_machine_step(rl_nes_machine *m);
/** @brief The bus at address with its side effects, at the current cycle, with no cycle spent and no open bus update. */
uint8_t rl_nes_machine_read_bus(rl_nes_machine *m, uint16_t address);
/** @brief A write to the bus at the current cycle, with no cycle spent and no open bus update. */
void rl_nes_machine_write_bus(rl_nes_machine *m, uint16_t address, uint8_t value);
/** @brief A CPU read: the bus, then open bus update and one cycle. */
uint8_t rl_nes_machine_read(rl_nes_machine *m, uint16_t address);
/** @brief A CPU write: the bus, then open bus update and one cycle. */
void rl_nes_machine_write(rl_nes_machine *m, uint16_t address, uint8_t value);
/** @brief Sets the buttons held on controller port (0 or 1) as RL_NES_PAD_* bits; they are sampled when the latch falls. */
void rl_nes_machine_set_pad(rl_nes_machine *m, unsigned port, uint8_t held);
/** @brief A read with no side effect: work RAM, the cartridge's ROM view, 0 elsewhere. */
uint8_t rl_nes_machine_peek(rl_nes_machine *m, uint16_t address);

#endif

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
 * cycle before it touches them. Open bus is the last value on the data bus:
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

/** @brief The machine's state. The cartridge is borrowed. */
typedef struct rl_nes_machine {
    rl_nes_ppu ppu;
    rl_nes_apu apu;
    uint8_t wram[2048];
    rl_nes_cart *cart;
    uint8_t region;
    uint8_t open_bus;
    uint8_t odd_cycle;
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
/** @brief A read with no side effect: work RAM, the cartridge's ROM view, 0 elsewhere. */
uint8_t rl_nes_machine_peek(rl_nes_machine *m, uint16_t address);

#endif

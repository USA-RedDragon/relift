/**
 * @file pokemini.h
 * @brief The Pokémon Mini machine around the S1C88: the 24-bit memory map,
 * the I/O register file at $2000-$20FF with its dispatch, the power-on state
 * without a BIOS, the interrupt controller, the timer block, the program
 * rendering chip (prc.h) with the CPU stall it imposes, the LCD controller
 * (lcd.h) with the 96 x 64 luminance frame it shows, the sound device
 * (audio.h) that timer 3 drives, the keys, shock and battery sensors
 * (input.h), the I/O port with the save EEPROM, the infrared transceiver and
 * the rumble motor (port.h, eeprom.h), and the S1C88 runtime's bus and
 * interrupt hooks.
 *
 * The memory window is the 24-bit bus as host memory: $000000-$000FFF the
 * BIOS area (0xFF: relift ships no BIOS and calls into it are high level),
 * $001000-$001FFF RAM (the frame buffer at $1000-$12FF), $002000-$0020FF
 * the registers (served by pokemini_io_read and pokemini_io_write, never
 * the window), $002100-$1FFFFF the cartridge (the image at its own offsets,
 * repeated every power of two at or above its size, 0xFF past its end) and
 * open bus above.
 *
 * Every register of $2000-$20FF has one class (pokemini_io_class): the
 * system control latches $00-$02, the timer block (timers.h), the interrupt
 * controller (irq.h), the PRC ($80-$8F), the LCD controller ($FE, $FF), the
 * sound device ($70, $71), the input device ($10, $52), the I/O port
 * ($60-$62), the unknown registers ($44-$47, $50, $51, $53-$55: kept with
 * the bits PokeMini keeps, $53 reading 0), a register a later device owns
 * (the colour PRC's $F0-$F7), which this machine keeps as a latch and
 * counts in unhandled, and open bus
 * for every address the hardware leaves unmapped, which reads the last byte
 * on the bus (open_bus, kept by the CPU layer).
 *
 * Time is in oscillator 1 clocks (rl_ctx.time, 4 MHz) from power on. The
 * machine is lazy: pokemini_catch_up runs the timers, the sound device and
 * the PRC to a clock, raising their interrupts at their own clocks and
 * handing the sound device every timer event, pokemini_next_event gives
 * the first clock at which one may rise, and pokemini_stall_end the clock
 * the CPU may run again while the PRC holds the bus.
 */
#ifndef RELIFT_POKEMINI_H
#define RELIFT_POKEMINI_H

#include <relift/s1c88/hook.h>

#include <stddef.h>
#include <stdint.h>

#include "audio.h"
#include "eeprom.h"
#include "input.h"
#include "irq.h"
#include "lcd.h"
#include "port.h"
#include "prc.h"
#include "timers.h"

/** @brief The guest bytes of the memory window: the cartridge bus's 21 bits. */
#define POKEMINI_MEM_SIZE 0x200000u
/** @brief The BIOS area. */
#define POKEMINI_BIOS_SIZE 0x1000u
/** @brief RAM. */
#define POKEMINI_RAM_BASE 0x1000u
#define POKEMINI_RAM_SIZE 0x1000u
/** @brief The register file. */
#define POKEMINI_IO_BASE 0x2000u
#define POKEMINI_IO_SIZE 0x100u
/** @brief The first cartridge address. */
#define POKEMINI_CART_BASE 0x2100u

/** @brief What answers a register of $2000-$20FF. */
typedef enum pokemini_io {
    /** @brief Nothing: the last byte on the bus. */
    POKEMINI_IO_OPEN = 0,
    /** @brief The system control latches $00-$02. */
    POKEMINI_IO_SYSTEM,
    /** @brief The timer block. */
    POKEMINI_IO_TIMERS,
    /** @brief The interrupt controller. */
    POKEMINI_IO_IRQ,
    /** @brief The program rendering chip. */
    POKEMINI_IO_PRC,
    /** @brief The LCD controller. */
    POKEMINI_IO_LCD,
    /** @brief The sound device. */
    POKEMINI_IO_AUDIO,
    /** @brief The keys and the battery sensor. */
    POKEMINI_IO_INPUT,
    /** @brief The I/O port. */
    POKEMINI_IO_PORT,
    /** @brief A register whose use is unknown: kept with the bits PokeMini keeps. */
    POKEMINI_IO_UNKNOWN,
    /** @brief A device of a later patch: kept as a latch, counted in unhandled. */
    POKEMINI_IO_LATER
} pokemini_io;

/**
 * @brief PokeMini's rule: a write of $53 also writes $54, $55 and $60, one
 * of $54 also $55 and $60, one of $55 also $60 (its register switch falls
 * through, marked as a question in its source); relift's machine runs
 * without it.
 */
#define POKEMINI_PM_FALLTHROUGH 0x01u
/** @brief SYS_CTRL2 bit 5: cartridge interrupts enabled. */
#define POKEMINI_SYS_CART_IRQ 0x20u
/** @brief The cartridge's interrupt sources: ejected, and its own line. */
#define POKEMINI_IRQ_CART_EJECT 0x13u
#define POKEMINI_IRQ_CART 0x14u

/** @brief The machine. */
typedef struct pokemini {
    uint8_t *mem;
    /** @brief SYS_CTRL1 to SYS_CTRL3. */
    uint8_t sys[3];
    /** @brief The latches of the POKEMINI_IO_LATER registers. */
    uint8_t latch[POKEMINI_IO_SIZE];
    /** @brief Accesses to POKEMINI_IO_LATER registers, by register. */
    uint32_t unhandled[POKEMINI_IO_SIZE];
    /** @brief The last byte on the data bus, which an open bus read returns. */
    uint8_t open_bus;
    pm_irq irq;
    pm_timers timers;
    pm_prc prc;
    pm_lcd lcd;
    pm_audio audio;
    pm_input input;
    pm_port port;
    /** @brief POKEMINI_PM_* rules in force. */
    uint8_t rules;
    rl_s1c88_bus bus;
    rl_s1c88_ints ints;
} pokemini;

/**
 * @brief Power on without a BIOS. mem is the window (at least
 * POKEMINI_MEM_SIZE bytes); rom the cartridge image, at most
 * POKEMINI_MEM_SIZE bytes. Returns 0, or -1 for an image that does not fit.
 */
int pokemini_init(pokemini *m, uint8_t *mem, const uint8_t *rom, size_t rom_len);
/** @brief The class of register reg (the low byte of $20xx). */
pokemini_io pokemini_io_class(uint8_t reg);
/** @brief Runs the timers, the sound device and the PRC to clock now. */
void pokemini_catch_up(pokemini *m, uint64_t now);
/** @brief Catches up to now: the clock the CPU may run again, now when the PRC does not stall it. */
uint64_t pokemini_stall_end(pokemini *m, uint64_t now);
/** @brief The frame the LCD shows: PM_LCD_HEIGHT rows of PM_LCD_WIDTH 8-bit luminances (255 white). */
const uint8_t *pokemini_frame(const pokemini *m);
/** @brief Register reg as the last catch-up left it, with no side effect on any device (the PRC's bus). */
uint8_t pokemini_io_peek(pokemini *m, uint8_t reg);
/** @brief The first clock after the machine's at which an interrupt may rise, or PM_NEVER. */
uint64_t pokemini_next_event(const pokemini *m);
/** @brief A read of register reg at clock now. */
uint8_t pokemini_io_read(pokemini *m, uint8_t reg, uint64_t now);
/** @brief A write of register reg at clock now. */
void pokemini_io_write(pokemini *m, uint8_t reg, uint8_t value, uint64_t now);
/** @brief Source irq rises at clock now (a device outside the timer block: PRC, keys, IR, shock, cartridge). */
void pokemini_raise(pokemini *m, uint8_t irq, uint64_t now);
/**
 * @brief The keys held become held (PM_KEY_* bits) at clock now; each key
 * newly pressed raises its source.
 */
void pokemini_keys(pokemini *m, uint8_t held, uint64_t now);
/** @brief The shock sensor's output becomes level at clock now; its rising edge raises source $10. */
void pokemini_shock(pokemini *m, int level, uint64_t now);
/** @brief The battery sensor reports low or not. */
void pokemini_battery(pokemini *m, int low);
/** @brief The IR receiver's output becomes level at clock now; a rising edge on the port's bit 0 raises source $0F. */
void pokemini_ir_rx(pokemini *m, int level, uint64_t now);
/** @brief Calls fn with each IR transmitter edge (its level and clock); NULL stops. */
void pokemini_ir_tx_hook(pokemini *m, pm_port_tx_fn fn, void *opaque);
/** @brief Whether the rumble motor runs. */
int pokemini_rumble(const pokemini *m);
/** @brief The save EEPROM's PM_EEPROM_SIZE bytes. */
const uint8_t *pokemini_eeprom(const pokemini *m);
/** @brief Loads len bytes (at most PM_EEPROM_SIZE) into the save EEPROM from offset 0. */
void pokemini_eeprom_load(pokemini *m, const uint8_t *src, size_t len);
/**
 * @brief The cartridge is pulled out (source $13) or asserts its interrupt
 * line (source $14, irq) at clock now: the source rises when SYS_CTRL2 bit
 * 5 enables cartridge interrupts.
 */
void pokemini_cart_irq(pokemini *m, uint8_t irq, uint64_t now);
/** @brief The bus of the register file for rl_s1c88_bus_map at POKEMINI_IO_BASE. */
const rl_s1c88_bus *pokemini_bus(const pokemini *m);
/** @brief The interrupt sources for rl_s1c88_attach. */
const rl_s1c88_ints *pokemini_ints(const pokemini *m);

#endif

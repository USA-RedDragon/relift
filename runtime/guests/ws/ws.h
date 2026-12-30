/**
 * @file ws.h
 * @brief The WonderSwan and WonderSwan Color machine without the CPU: the
 * 20-bit memory map in a host window (internal RAM, cartridge SRAM, the two
 * 64 KiB ROM banks and the linear ROM window through the bank ports), the
 * SoC's port file, the interrupt controller, the line counter and the
 * HBlank and VBlank timers, the post-boot state and the internal EEPROM.
 *
 * Lifted code reads and writes internal RAM and SRAM straight in the window
 * and reads the ROM windows there too; ws_map_rom keeps the window's ROM
 * bytes those the bank ports select. Port accesses and writes to the ROM
 * windows come here.
 *
 * Display, sound, the cartridge EEPROM and RTC, the serial port, DMA and
 * the keypad are later stages: their ports are plain registers for now,
 * marked "Later stage" where they are kept (ws_port_write). Lifted code
 * writes the window directly, so a mono SoC's internal RAM above 16 KiB
 * (which reads 0x90 and drops writes on hardware) takes writes here.
 */
#ifndef RELIFT_WS_H
#define RELIFT_WS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief The CPU clock and the machine's tick: 3.072 MHz. */
#define WS_HZ 3072000u
/** @brief The size of the host window: the 1 MiB of the 20-bit bus. */
#define WS_MEM_SIZE 0x100000u
/** @brief Internal RAM of the mono and Color SoCs. */
#define WS_IRAM_MONO 0x4000u
#define WS_IRAM_COLOR 0x10000u
/** @brief The cartridge SRAM window and the ROM windows. */
#define WS_SRAM_BASE 0x10000u
#define WS_ROM0_BASE 0x20000u
#define WS_ROM1_BASE 0x30000u
#define WS_LINEAR_BASE 0x40000u
/** @brief Boot ROM sizes (a user-supplied image, never shipped). */
#define WS_BOOT_MONO 0x1000u
#define WS_BOOT_COLOR 0x2000u
/** @brief Internal EEPROM sizes in bytes. */
#define WS_EEPROM_MONO 128u
#define WS_EEPROM_COLOR 2048u
/** @brief CPU clocks of one display line and the lines of a frame at the boot LCD_VTOTAL. */
#define WS_LINE_CLOCKS 256u

/** @brief The SoC interrupt sources by their bit in the controller's ports. */
enum {
    WS_IRQ_SERIAL_SEND = 0,
    WS_IRQ_KEY = 1,
    WS_IRQ_CARTRIDGE = 2,
    WS_IRQ_SERIAL_RECEIVE = 3,
    WS_IRQ_LINE = 4,
    WS_IRQ_VBLANK_TIMER = 5,
    WS_IRQ_VBLANK = 6,
    WS_IRQ_HBLANK_TIMER = 7,
};

/** @brief The ports the machine reads or acts on. */
enum {
    WS_PORT_LINE_CUR = 0x02,
    WS_PORT_LINE_CMP = 0x03,
    WS_PORT_VTOTAL = 0x16,
    WS_PORT_VSYNC = 0x17,
    WS_PORT_HW_FLAGS = 0xA0,
    WS_PORT_TMR_CTRL = 0xA2,
    WS_PORT_HTMR_FREQ = 0xA4,
    WS_PORT_VTMR_FREQ = 0xA6,
    WS_PORT_HTMR_CTR = 0xA8,
    WS_PORT_VTMR_CTR = 0xAA,
    WS_PORT_INT_BASE = 0xB0,
    WS_PORT_INT_ENABLE = 0xB2,
    WS_PORT_INT_STATUS = 0xB4,
    WS_PORT_INT_ACK = 0xB6,
    WS_PORT_BANK_ROM2 = 0xC0,
    WS_PORT_BANK_SRAM = 0xC1,
    WS_PORT_BANK_ROM0 = 0xC2,
    WS_PORT_BANK_ROM1 = 0xC3,
};

/** @brief One of the display timers. */
typedef struct ws_timer {
    bool enable, repeat;
    uint16_t frequency, counter;
} ws_timer;

/** @brief What ws_init needs. */
typedef struct ws_config {
    /** @brief The WonderSwan Color SoC (else the mono one). */
    bool color;
    /** @brief The cartridge image, whole 64 KiB banks; the machine keeps the pointer. */
    const uint8_t *rom;
    size_t rom_len;
    /** @brief The cartridge SRAM size in bytes (power of two, or 0 for none). */
    size_t sram_len;
    /** @brief A user-supplied boot ROM (4 KiB mono, 8 KiB Color), or NULL for the post-boot state of ws_boot_state. */
    const uint8_t *boot;
    size_t boot_len;
    /** @brief The user's internal EEPROM image (128 bytes mono, 2048 Color), or NULL for the factory defaults. */
    const uint8_t *eeprom;
    size_t eeprom_len;
} ws_config;

/** @brief The machine. */
typedef struct ws {
    bool color;
    uint8_t *mem;
    const uint8_t *rom;
    size_t rom_len;
    uint8_t *sram;
    size_t sram_len;
    const uint8_t *boot;
    size_t boot_len;
    /** @brief The port file: the last value written, or the state of a register that is plain for now. */
    uint8_t port[0x100];
    /** @brief The bank registers, 16 bits as ares keeps them (the high bytes are Color ports). */
    uint16_t rom_bank0, rom_bank1, rom_bank2, sram_bank;
    /** @brief HW_FLAGS: the boot ROM is locked out, the ROM bus is 16 bits, ROM accesses wait one clock. */
    bool lockout, rom_word, rom_wait;
    /** @brief The interrupt controller. */
    uint8_t int_base, int_enable, int_status;
    /** @brief The display line counter, its compare and the timers. */
    uint8_t line, line_cmp, vtotal, vsync;
    ws_timer htimer, vtimer;
    /** @brief The tick of the next line start and the lines run. */
    uint64_t next_line, lines, frames;
    /** @brief The internal EEPROM (later stage: its ports are plain registers). */
    uint8_t eeprom[WS_EEPROM_COLOR];
    size_t eeprom_len;
    /** @brief The SRAM bank mapped in the window, for ws_map_sram's write-back. */
    uint32_t sram_mapped;
    /** @brief Interrupts the controller raised, by source. */
    uint32_t raised[8];
    /** @brief Called when the controller's request changes. */
    void (*on_irq)(void *user);
    /** @brief Called at each frame edge (the line counter wraps to 0) with the frame count before it. */
    void (*on_frame)(void *user, uint64_t frame);
    /** @brief Called after the bank ports or the lockout remapped the ROM windows. */
    void (*on_map)(void *user);
    void *user;
} ws;

/**
 * @brief Powers the machine on into mem (WS_MEM_SIZE bytes): the window
 * cleared, the ROM windows mapped, the internal EEPROM loaded, and the port
 * file in the post-boot state of ws_boot_state when no boot ROM is given, or
 * at power-on with the boot ROM mapped at the top when one is. Returns 0 or
 * -1 (a bad image, boot ROM or EEPROM size, out of memory).
 */
int ws_init(ws *m, uint8_t *mem, const ws_config *cfg);
/** @brief Frees the SRAM. */
void ws_free(ws *m);

/**
 * @brief The register and port state the boot ROM leaves at FFFF:0000 when
 * no boot ROM is supplied (see ws.c for the sources). The CPU registers go
 * to the CPU layer through ws_boot_regs.
 */
void ws_boot_state(ws *m);

/** @brief The CPU registers of the post-boot state, in the order AW CW DW BW SP BP IX IY DS1 PS SS DS0 PSW. */
typedef struct ws_regs {
    uint16_t r[8];
    uint16_t es, cs, ss, ds, psw;
} ws_regs;
/** @brief The CPU registers ws_boot_state's state starts with. */
void ws_boot_regs(const ws *m, ws_regs *out);

/** @brief Maps the ROM windows (and the boot ROM while it is not locked out) into the host window. */
void ws_map_rom(ws *m);
/** @brief The image offset the 20-bit ROM address addr reads, or -1 for none (padding or no image). */
long ws_rom_offset(const ws *m, uint32_t addr);
/** @brief The image bank (offset >> 16) of the 64 KiB at 20-bit ROM address addr, or -1. */
int ws_rom_bank(const ws *m, uint32_t addr);
/** @brief True while the boot ROM covers addr (not locked out, in its top-aligned range). */
bool ws_boot_covers(const ws *m, uint32_t addr);

/** @brief A port read (port is 16 bits; only 0x00-0xFF reach the SoC, as ares decodes them). */
uint8_t ws_port_read(ws *m, uint16_t port);
/**
 * @brief A port write. Later stage: the display (00-3F), DMA (40-49), sound
 * (4A-9E), keypad (B5), serial (B1, B3), internal EEPROM (BA-BE) and the
 * cartridge EEPROM, RTC and GPO (C4-CE) ports keep the written value only.
 */
void ws_port_write(ws *m, uint16_t port, uint8_t v);
/** @brief A memory write the window does not take (the ROM windows): dropped, as the SoC blocks it. */
void ws_rom_write(ws *m, uint32_t addr, uint8_t v);

/** @brief Runs the display line counter and timers up to tick to. */
void ws_catch_up(ws *m, uint64_t to);
/** @brief The tick of the machine's next change (the next line start). */
uint64_t ws_next_event(const ws *m);
/** @brief The vector the CPU takes now (when IE is set), or -1: the base with the highest status bit, as ares polls. */
int ws_request(const ws *m);
/** @brief Raises source irq when it is enabled (an edge, as ares's raise). */
void ws_raise(ws *m, unsigned irq);

#endif

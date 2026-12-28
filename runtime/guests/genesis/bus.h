/**
 * @file bus.h
 * @brief The Mega Drive's two buses: the 68000 map (cartridge ROM with its
 * SRAM and bank registers, 64 KiB of work RAM, the Z80 window, the I/O
 * area, the Z80 bus request and reset registers, TMSS, the VDP and the
 * expansion slot) and the Z80 map (8 KiB of RAM, the YM2612, the bank
 * register, the VDP and PSG ports and the 32 KiB window into 68000 space),
 * and the arbitration between them.
 *
 * Time is the master clock (53.693175 MHz NTSC, 53.203424 MHz PAL), counted
 * from power on: the 68000 runs one clock per 7, the Z80 one per 15. Every
 * access takes the master clock it happens at, so the devices behind the
 * ports can catch up to it first.
 *
 * The 68000 map dispatches on 64 KiB pages: a page is ROM read in place,
 * work RAM, or a device that decodes the address. Cartridge pages are
 * re-pointed when a bank register changes.
 *
 * The Z80 runs only while its reset line is released and the 68000 does
 * not hold its bus. A bus request is seen by the Z80 at its next clock
 * step (md_bus_z80_step): from then on the 68000 may use Z80 space, the
 * busy flag ($A11100 bit 8) reads 0, and the Z80 stays stopped until the
 * request is released and the Z80 steps again. While the Z80 is held in
 * reset its bus is not granted. Each 68000 access to Z80 space costs the
 * 68000 one wait clock; each Z80 access to 68000 space costs the Z80 three
 * clocks, waits for a running 68000-to-VDP DMA to release the bus, and
 * steals 68 master clocks from the 68000. The machine charges both from
 * the counters here.
 */
#ifndef RELIFT_GENESIS_BUS_H
#define RELIFT_GENESIS_BUS_H

#include "md_eeprom.h"
#include "md_spi_eeprom.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief Master clock rates. */
#define MD_MCLK_NTSC 53693175u
#define MD_MCLK_PAL 53203424u
/** @brief Master clocks per 68000 clock and per Z80 clock. */
#define MD_M68K_DIV 7u
#define MD_Z80_DIV 15u
/** @brief The 68000 wait for one access to Z80 space, in master clocks. */
#define MD_BUS_Z80_WAIT (1u * MD_M68K_DIV)
/** @brief Master clocks a Z80 access to 68000 space takes from the 68000. */
#define MD_BUS_Z80_STEAL 68u
/** @brief Z80 clocks a Z80 access to 68000 space takes before the bus is free. */
#define MD_BUS_Z80_EXTERNAL 3u
/** @brief A bank register that maps no ROM. */
#define MD_BANK_NONE 0x100u

/** @brief What a 68000 page holds. */
typedef enum md_page_kind {
    /** @brief Open bus: reads return the open-bus word, writes are lost. */
    MD_PAGE_OPEN = 0,
    /** @brief Cartridge ROM read in place (the page's pointer); writes are lost. */
    MD_PAGE_ROM = 1,
    /** @brief Cartridge space decoded per access: SRAM, an unmapped bank, the end of the ROM. */
    MD_PAGE_CART = 2,
    /** @brief The expansion slot ($400000-$7FFFFF, or the boot area when the expansion boots). */
    MD_PAGE_EXP = 3,
    /** @brief The Z80 window $A00000-$A0FFFF. */
    MD_PAGE_Z80 = 4,
    /** @brief The I/O and control area $A10000-$BFFFFF. */
    MD_PAGE_IO = 5,
    /** @brief The VDP ports $C00000-$DFFFFF. */
    MD_PAGE_VDP = 6,
    /** @brief Work RAM, mirrored over $E00000-$FFFFFF. */
    MD_PAGE_RAM = 7,
} md_page_kind;

/** @brief How the cartridge's SRAM sits on the data bus. */
typedef enum md_sram_lanes {
    /** @brief No SRAM. */
    MD_SRAM_NONE = 0,
    /** @brief One byte per odd address (D0-D7), the common wiring. */
    MD_SRAM_ODD = 1,
    /** @brief One byte per even address (D8-D15). */
    MD_SRAM_EVEN = 2,
    /** @brief Words. */
    MD_SRAM_WORD = 3,
} md_sram_lanes;

/** @brief Optional cartridge-side decoder for the /TIME select at $A13000-$A130FF. */
typedef struct md_cart_time {
    void *opaque;
    uint16_t (*read)(void *opaque, uint64_t now, uint32_t addr, bool upper, bool lower, uint16_t open);
    /** @brief Return true when the cartridge handled the write instead of the built-in SRAM/SSF2 decoder. */
    bool (*write)(void *opaque, uint64_t now, uint32_t addr, bool upper, bool lower, uint16_t data);
} md_cart_time;

/**
 * @brief Cartridge-side /DTACK and data for 68000 cycles in the externally acknowledged windows.
 * The address is the aligned 24-bit address; upper/lower select the CPU byte lanes. Return false for
 * an unacknowledged cycle, which holds the CPU until the machine is stopped. Supported windows are
 * $800000-$9fffff, $a15000-$a15fff and $b00000-$bfffff. Without a decoder those windows do
 * not acknowledge 68000 cycles. Other addresses use the ordinary cartridge map.
 */
typedef struct md_cart_decode {
    void *opaque;
    bool (*read)(void *opaque, uint64_t now, uint32_t addr, bool upper, bool lower, uint16_t *data);
    bool (*write)(void *opaque, uint64_t now, uint32_t addr, bool upper, bool lower, uint16_t data);
} md_cart_decode;

/** @brief Optional cartridge SL1/SR1 source in host PCM units, evaluated on the console's mixer clock. */
typedef struct md_cart_audio {
    void *opaque;
    void (*sample)(void *opaque, uint64_t master, int16_t *left, int16_t *right);
} md_cart_audio;

typedef struct md_cart_reset {
    void *opaque;
    void (*changed)(void *opaque, bool mres_asserted, bool vres_asserted);
} md_cart_reset;

/** @brief The cartridge as the bus sees it. */
typedef struct md_cart {
    const md_cart_reset *reset;
    /** @brief The ROM image, big endian words; it must outlive the bus. */
    const uint8_t *rom;
    uint32_t rom_size;
    /** @brief Optional analog input represented as two sampled PCM channels. */
    const md_cart_audio *audio;
    /** @brief Battery RAM the bus reads and writes in place, or NULL. */
    uint8_t *sram;
    /** @brief Bytes of sram. */
    uint32_t sram_size;
    /** @brief First and last 68000 address of the SRAM window. */
    uint32_t sram_start, sram_end;
    md_sram_lanes sram_lanes;
    /**
     * @brief The SSF2 board ($A130F3-$A130FF bank registers with SRAM only while $A130F1 bit 0 is set, always
     * writable); otherwise the plain board, whose SRAM is also visible where no ROM bank is mapped and is
     * write protected by $A130F1 bit 1.
     */
    bool ssf2;
    /** @brief Extended-SSF: word-only control registers, selectable slot zero, and battery RAM on page 31. */
    bool ssf_extended;
    const md_cart_time *time;
    const md_cart_decode *decode;
    /** @brief A serial EEPROM board uses the sram pointer as its persistent backing store instead of parallel SRAM. */
    const md_eeprom_config *eeprom;
    /** @brief A cartridge with a 64 KiB SPI EEPROM in sram, selected by its private /TIME mapper. */
    bool spi_eeprom;
    /** @brief The Rainbow board adds a selectable eight-bit bank register mode to the SSF2 layout. */
    bool rainbow;
    /** @brief Optional cartridge video source behind the VDP backdrop. */
    const struct md_vdp_underlay *underlay;
} md_cart;

/**
 * @brief The Sega CD's view of the bus: $400000-$7FFFFF and the $A12000-$A120FF registers. With boot set the
 * expansion answers $000000-$3FFFFF instead and the cartridge moves to $400000-$7FFFFF, as with no bootable
 * cartridge in the slot. Every callback is optional; a missing read returns the open-bus word.
 */
typedef struct rl_md_expansion {
    void *opaque;
    bool boot;
    /** @brief A read of addr (even) with the byte lanes upper (D8-D15) and lower (D0-D7). */
    uint16_t (*read)(void *opaque, uint64_t now, uint32_t addr, bool upper, bool lower, uint16_t open);
    void (*write)(void *opaque, uint64_t now, uint32_t addr, bool upper, bool lower, uint16_t data);
    /** @brief The registers at $A12000-$A120FF. */
    uint16_t (*read_io)(void *opaque, uint64_t now, uint32_t addr, bool upper, bool lower, uint16_t open);
    void (*write_io)(void *opaque, uint64_t now, uint32_t addr, bool upper, bool lower, uint16_t data);
    /** @brief A physical work RAM write at offset off for size bytes, including power-on clear. */
    void (*wram_written)(void *opaque, uint32_t off, uint32_t size);
} rl_md_expansion;

/**
 * @brief The devices behind the bus's ports, filled in by the machine. A missing read returns the open-bus
 * value; a missing write is lost.
 */
typedef struct md_bus_ports {
    void *opaque;
    /** @brief The VDP at port (address bits 0-4, even), with the byte lanes; the PSG is behind port 0x10. */
    uint16_t (*vdp_read)(void *opaque, uint64_t now, uint32_t port, bool upper, bool lower, uint16_t open);
    void (*vdp_write)(void *opaque, uint64_t now, uint32_t port, bool upper, bool lower, uint16_t data);
    /** @brief The YM2612 at port 0 to 3 (A1, A0). */
    uint8_t (*ym_read)(void *opaque, uint64_t now, uint32_t port);
    void (*ym_write)(void *opaque, uint64_t now, uint32_t port, uint8_t data);
    /** @brief The I/O chip register reg (0 to 15: $A10001 + 2 reg). */
    uint8_t (*io_read)(void *opaque, uint64_t now, uint32_t reg);
    void (*io_write)(void *opaque, uint64_t now, uint32_t reg, uint8_t data);
    /** @brief The Z80's reset line was released: the machine restarts the Z80 and resets the YM2612. */
    void (*z80_restart)(void *opaque, uint64_t now);
} md_bus_ports;

/** @brief A 68000 page. */
typedef struct md_page {
    uint8_t kind;
    /** @brief For MD_PAGE_ROM, the page's first byte. */
    const uint8_t *ptr;
} md_page;

/** @brief Both buses. */
typedef struct md_bus {
    md_page page[256];
    md_cart cart;
    /** @brief The bank register of each 512 KiB window of $000000-$3FFFFF, MD_BANK_NONE for none. */
    uint16_t bank[8];
    bool rainbow_mode;
    bool sram_enable;
    bool sram_writable;
    bool cart_swapped;
    bool save_dirty;
    const char *save_path;
    md_eeprom eeprom;
    md_spi_eeprom spi;
    bool eeprom_active;

    uint8_t ram[0x10000];
    uint8_t zram[0x2000];

    /** @brief The Z80's reset line (1 runs), the 68000's bus request line and the Z80's latch of it. */
    bool z80_res;
    bool z80_busreq;
    bool z80_busreq_latch;
    /** @brief The Z80 bank register: 68000 address bits 15-23 of the window at $8000. */
    uint16_t z80_bank;
    /** @brief Master clocks per Z80 cycle, including the VDP clock select. */
    uint8_t z80_div;

    /** @brief TMSS: whether the console has it, the two halves of the 'SEGA' lock and the cartridge select. */
    bool tmss;
    bool tmss_vdp[2];
    bool tmss_rom_enable;
    /** @brief The TMSS boot ROM shown while tmss_rom_enable is clear, or NULL to keep the cartridge. */
    const uint8_t *tmss_rom;
    uint32_t tmss_rom_size;

    /** @brief The word an undecoded read returns (the 68000's last prefetch). */
    uint16_t open_bus;
    /** @brief Master clocks the 68000 owes for its Z80 space accesses and for the Z80's accesses of its bus. */
    uint64_t m68k_wait;
    /** @brief The master clock until which a 68000-to-VDP DMA holds the 68000 bus. */
    uint64_t dma_until;
    /** @brief Z80 clocks the last Z80 access to 68000 space took. */
    uint32_t z80_wait;

    const rl_md_expansion *exp;
    md_bus_ports ports;
} md_bus;

/** @brief Power on with cart (copied) and the console's TMSS: RAM cleared, banks at their power-on values, Z80 held in reset. */
void md_bus_reset(md_bus *b, const md_cart *cart, bool tmss);
/** @brief Load battery RAM from a resolved per-game save path after power-on. NULL or empty disables saves.
 * Returns 0 on success or if there is no old file, -1 for an unreadable or wrong-sized file. Path must outlive the bus. */
int md_cart_save_attach(md_bus *b, const char *path);
/** @brief Atomically persist changed battery RAM on the attached path. Returns 0 if clean or written, -1 on failure. */
int md_cart_save_flush(md_bus *b);
/** @brief Connects the expansion (NULL for none) and re-points the pages. */
void md_bus_set_expansion(md_bus *b, const rl_md_expansion *exp);

/** @brief The 68000 reads the word at addr (bit 0 ignored) with the byte lanes upper and lower. */
uint16_t md_bus_read(md_bus *b, uint64_t now, uint32_t addr, bool upper, bool lower);
/** @brief The 68000 writes data at addr (bit 0 ignored) on the byte lanes upper and lower. */
void md_bus_write(md_bus *b, uint64_t now, uint32_t addr, bool upper, bool lower, uint16_t data);
/** @brief A 68000 word read. */
uint16_t md_bus_read16(md_bus *b, uint64_t now, uint32_t addr);
/** @brief A 68000 byte read. */
uint8_t md_bus_read8(md_bus *b, uint64_t now, uint32_t addr);
/** @brief A 68000 word write. */
void md_bus_write16(md_bus *b, uint64_t now, uint32_t addr, uint16_t data);
/** @brief A 68000 byte write: the byte is on both halves of the data bus. */
void md_bus_write8(md_bus *b, uint64_t now, uint32_t addr, uint8_t data);
/** @brief Return the original addressed byte for 68000 TAS; only the Model 3 VA2-style board writes back. */
uint8_t md_bus_tas(md_bus *b, uint64_t now, uint32_t addr, bool write_back);

/** @brief The Z80 reads addr. Sets z80_wait. */
uint8_t md_bus_z80_read(md_bus *b, uint64_t now, uint16_t addr);
/** @brief The Z80 writes addr. Sets z80_wait. */
void md_bus_z80_write(md_bus *b, uint64_t now, uint16_t addr, uint8_t data);
/** @brief The Z80 takes a clock step: it latches the bus request. The machine calls it at least once per Z80 instruction, and per clock while the Z80 is stopped. */
void md_bus_z80_step(md_bus *b);
/** @brief Whether the Z80 may run: reset released and no bus request latched. */
bool md_bus_z80_runs(const md_bus *b);
/** @brief Whether the 68000 has the Z80's bus: the Z80 runs out of reset and has latched the request. */
bool md_bus_z80_granted(const md_bus *b);

/** @brief The kind of the page that holds addr. */
md_page_kind md_bus_page_kind(const md_bus *b, uint32_t addr);

#endif

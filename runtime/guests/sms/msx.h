/**
 * @file msx.h
 * @brief The MSX1 parts of the Sega 8-bit machine (SMS_SYSTEM_MSX1): four
 * primary slots of four 16 KiB pages chosen by port 0xA8, the subslot register
 * at 0xFFFF of an expanded slot, the 32 KiB BIOS, 64 KiB of RAM, the cartridge
 * boards (plain, ASCII8, ASCII16, Konami, Konami SCC), the i8255 PPI with the
 * keyboard, and the AY-3-8910 with the two joystick ports.
 *
 * The default machine is ares's MSX: slot 0 the BIOS (0x0000-0x7FFF, 0xFF
 * above), slot 1 the cartridge, slot 2 the second cartridge or nothing, slot 3
 * the RAM, no slot expanded. Port 0xA8 is a register of the machine, as in
 * ares: it powers on as 0xE4 (page n in slot n) and the PPI's mode set leaves
 * it alone. A BIOS sets it before it relies on it.
 *
 * Timing: a real MSX1 inserts one wait state in every M1 cycle, so every
 * opcode fetch, each prefix byte included, takes one more T-state. ares leaves
 * it out (an ares inaccuracy). The machine keeps the extra T-states per M1 as
 * sms_msx.m1_wait: 1 by default (the hardware), 0 with sms_msx_config.no_m1_wait
 * for frame-by-frame comparisons with the ares oracle. The run loop charges
 * it through sms_msx_m1_extra.
 *
 * Inputs: the low 8 bits of a mask are what an input script carries: the
 * stick and both triggers of joystick port 1 (SMS_BUTTON_UP to SMS_BUTTON_2),
 * the space bar and F1. Bits 8 to 13 are joystick port 2 in the same order,
 * bits 16 to 23 keyboard row 8 (space, home, insert, delete, left, up, down,
 * right) and bits 24 to 31 keyboard row 7 (F4, F5, escape, tab, stop,
 * backspace, select, return), a set bit for a pressed key. The rest of the
 * keyboard is a bitmap of SMS_PPI_ROWS bytes the host sets with
 * sms_msx_keys; a key reads as pressed when either source holds it.
 */
#ifndef RELIFT_SMS_MSX_H
#define RELIFT_SMS_MSX_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ay8910.h"
#include "ppi8255.h"

struct sms;

/** @brief What a slot (primary, secondary) holds. */
typedef enum sms_msx_device {
    SMS_MSX_EMPTY = 0,
    SMS_MSX_BIOS = 1,
    SMS_MSX_CART1 = 2,
    SMS_MSX_CART2 = 3,
    SMS_MSX_RAM = 4,
} sms_msx_device;

/** @brief Where a plain cartridge loads. */
typedef enum sms_msx_load {
    /** @brief From the AB header, as relift-sms-formats guesses it. */
    SMS_MSX_LOAD_AUTO = 0,
    SMS_MSX_LOAD_PAGE0 = 1,
    SMS_MSX_LOAD_PAGE1 = 2,
    SMS_MSX_LOAD_PAGE2 = 3,
} sms_msx_load;

/** @brief Bits of an MSX input mask beyond the stick and the triggers. */
enum {
    SMS_MSX_TRIGGER_A = 1u << 4,
    SMS_MSX_TRIGGER_B = 1u << 5,
    SMS_MSX_SPACE = 1u << 6,
    SMS_MSX_F1 = 1u << 7,
    /** @brief Joystick port 2: the port 1 bits shifted up by 8. */
    SMS_MSX_PORT2_SHIFT = 8,
    /** @brief Keyboard row 8 as pressed bits at bits 16 to 23. */
    SMS_MSX_ROW8_SHIFT = 16,
    /** @brief Keyboard row 7 as pressed bits at bits 24 to 31. */
    SMS_MSX_ROW7_SHIFT = 24,
};

/** @brief A cartridge in slot 1 or 2. */
typedef struct sms_msx_cart {
    /** @brief The image padded to a power of two by mirroring, or NULL for none. */
    const uint8_t *rom;
    uint32_t rom_mask;
    uint32_t rom_size;
    /** @brief SMS_MAPPER_ASCII8 to SMS_MAPPER_ASCII16_SRAM, or any other mapper for the plain board. */
    int mapper;
    /** @brief The plain board's first page (0 to 3). */
    uint8_t base_page;
    /** @brief Bank registers: four 8 KiB banks, or two 16 KiB banks in 0 and 1 (ASCII16). */
    uint8_t bank[4];
    /** @brief The machine whose cart RAM is the SRAM of an SRAM board, or NULL. */
    struct sms *sram;
    uint32_t sram_mask;
    /** @brief The bank register bit that maps the SRAM. */
    uint32_t sram_bit;
} sms_msx_cart;

/** @brief What the CPU sees in one 16 KiB page. */
typedef struct sms_msx_page {
    uint8_t primary;
    /** @brief The subslot, 0 when the primary slot is not expanded. */
    uint8_t secondary;
    sms_msx_device device;
    /**
     * @brief For each 8 KiB half, the 8 KiB unit of the device it shows (in the padded cartridge image, the BIOS or
     * the RAM), or -1 for open bus.
     */
    int32_t unit[2];
} sms_msx_page;

/** @brief The MSX1 state inside the machine. */
typedef struct sms_msx {
    uint8_t ram[0x10000];
    /** @brief The BIOS image, 0xFF past the image given. */
    uint8_t bios[0x8000];
    /** @brief Port 0xA8: the primary slot of page n in bits 2n and 2n+1. */
    uint8_t primary;
    /** @brief Each primary slot's subslot register, written at 0xFFFF while it is expanded and shown in page 3. */
    uint8_t secondary[4];
    /** @brief Bit n set when primary slot n is expanded. */
    uint8_t expanded;
    /** @brief The device at each primary and secondary slot (sms_msx_device). */
    uint8_t layout[4][4];
    sms_msx_cart cart[2];
    /** @brief The second cartridge's padded copy. */
    uint8_t *cart2;
    sms_ppi ppi;
    sms_ay ay;
    /** @brief AY port B bit 6: joystick port 2 is read through AY port A. */
    bool port2;
    /** @brief Keys the host holds: bit n of row r for key (r, n). */
    uint8_t keys[SMS_PPI_ROWS];
    /** @brief Direction latches of the two joysticks. */
    uint8_t pad_state[2][6];
    /** @brief Extra T-states per M1 cycle the run loop charges: 1 like the hardware, 0 like ares. */
    uint8_t m1_wait;
    /** @brief Bumped whenever what a page shows may change: port 0xA8, a subslot register, a bank register. */
    uint32_t view_gen;
    /** @brief The machine's bounded cart RAM accessors for the SRAM boards, set by sms_init before sms_msx_init. */
    uint8_t (*sram_read)(const struct sms *m, uint32_t addr);
    void (*sram_write)(struct sms *m, uint32_t addr, uint8_t data);
} sms_msx;

/** @brief Settings of the MSX machine in sms_config. */
typedef struct sms_msx_config {
    /** @brief Where a plain cartridge loads. */
    sms_msx_load load;
    /** @brief Bit n set to expand primary slot n; an expanded slot keeps its device in subslot 0. */
    uint8_t expanded;
    /** @brief The second cartridge (copied), or NULL for an empty slot 2, with its mapper and load page. */
    const uint8_t *cart2;
    size_t cart2_len;
    int cart2_mapper;
    sms_msx_load cart2_load;
    /** @brief Leaves out the M1 wait state (m1_wait 0), only to compare with ares frame by frame; off by default. */
    bool no_m1_wait;
} sms_msx_config;

/** @brief Sets up the MSX state (called by sms_init after the ROM copy). Returns 0, or -1 when out of memory. */
int sms_msx_init(struct sms *m, const uint8_t *bios, size_t bios_len, const sms_msx_config *cfg);
/** @brief Frees the second cartridge. */
void sms_msx_free(struct sms *m);
/** @brief The byte at addr through the slots, with no side effects. */
uint8_t sms_msx_peek(const struct sms *m, uint16_t addr);
/** @brief A memory write through the slots. */
void sms_msx_write(struct sms *m, uint16_t addr, uint8_t data);
/** @brief A port read other than the VDP's; 0xFF for an unused port. */
uint8_t sms_msx_in(struct sms *m, uint8_t port, uint64_t now);
/** @brief A port write other than the VDP's. */
void sms_msx_out(struct sms *m, uint8_t port, uint8_t data, uint64_t now);
/** @brief What page (0 to 3) shows now. */
void sms_msx_page_view(const struct sms *m, unsigned page, sms_msx_page *out);
/** @brief Presses or releases the key at row (0-10), column (0-7) of the host's keyboard bitmap. */
void sms_msx_key(struct sms *m, unsigned row, unsigned column, bool down);
/** @brief Replaces the host's keyboard bitmap (SMS_PPI_ROWS bytes). */
void sms_msx_keys(struct sms *m, const uint8_t rows[SMS_PPI_ROWS]);
/**
 * @brief The extra T-states of the M1 wait for the instruction whose first two bytes are op0 and op1: m1_wait for
 * each M1 cycle, two for a CB, ED, DD or FD prefixed opcode (DD CB and FD CB too: their third and fourth bytes are
 * plain reads), one otherwise. An interrupt acknowledge is one M1 cycle more.
 */
uint32_t sms_msx_m1_extra(const struct sms *m, uint8_t op0, uint8_t op1);
/** @brief The keys of row (0-15) held now by either source, as pressed bits. */
uint8_t sms_msx_row(const struct sms *m, unsigned row);

#endif

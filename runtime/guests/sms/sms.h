/**
 * @file sms.h
 * @brief The Master System and Game Gear machine: the memory map and the
 * cartridge mappers, the I/O ports and controllers, and the time that ties
 * the CPU's T-states to the VDP's clock.
 *
 * The machine counts CPU T-states from power on. The VDP runs at three
 * times the CPU's rate, and its work is placed on that timeline the way
 * ares places it: each chip has an integer frequency (the colour burst plus
 * one half, truncated) and a clock step of (2^63 - 1) / frequency, so the
 * VDP work of count p is visible to a CPU access at T-state t when
 * p * vdp_step <= t * cpu_step. The machine brings the VDP up to the CPU at
 * every port access and when the CPU reaches the next interrupt or frame
 * edge (sms_next_event).
 *
 * Inputs change at frame edges: the buttons held during frame n (counted
 * from 0 at power on) are the n-th entry of the input script, or, without
 * one, what the input function gives at the edge before frame n.
 */
#ifndef RELIFT_SMS_MACHINE_H
#define RELIFT_SMS_MACHINE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "msx.h"
#include "psg.h"
#include "tms9918.h"
#include "vdp.h"
#include "ym2413.h"

/** @brief The console. */
typedef enum sms_system {
    /** @brief A Master System II. */
    SMS_SYSTEM_MS = 0,
    /** @brief A Game Gear running a Game Gear cartridge. */
    SMS_SYSTEM_GG = 1,
    /** @brief A Game Gear running a Master System cartridge (the adapter's mode). */
    SMS_SYSTEM_GG_MS = 2,
    /** @brief An SG-1000: the TMS9918A, 1 KiB of RAM, a linear cartridge. */
    SMS_SYSTEM_SG = 3,
    /**
     * @brief A ColecoVision: the TMS9918A with its interrupt on the Z80's NMI, the SN76489AN, an 8 KiB BIOS at
     * 0x0000, 1 KiB of RAM at 0x6000 mirrored to 0x7FFF and the cartridge at 0x8000.
     */
    SMS_SYSTEM_CV = 4,
    /**
     * @brief An MSX1 (msx.h): the TMS9918A at ports 0x98 and 0x99 with its interrupt on the Z80's INT line, the
     * AY-3-8910 at 0xA0 to 0xA2, the i8255 PPI at 0xA8 to 0xAB, four primary slots (the 32 KiB BIOS in slot 0, the
     * cartridge in slot 1, a second cartridge or nothing in slot 2, 64 KiB of RAM in slot 3).
     *
     * A real MSX1 adds one wait state to every M1 cycle: each opcode fetch, each prefix byte included, takes one
     * T-state more. The machine cannot see fetches, so the run loop charges it: sms_msx_m1_extra gives the extra
     * T-states of an instruction (the lifted-code cost model needs this per-console extra-cycles-per-M1 hook). It is
     * on by default; sms_msx_config.no_m1_wait leaves it out, which ares does, only for frame-by-frame comparisons
     * with the ares oracle. A later check should measure the timing against openMSX run as an unmodified binary.
     */
    SMS_SYSTEM_MSX1 = 5,
} sms_system;

/** @brief Whether the console's video chip is the TMS9918A (sms.tms) rather than the Sega VDP (sms.vdp). */
static inline bool sms_system_tms(sms_system system)
{
    return system == SMS_SYSTEM_SG || system == SMS_SYSTEM_CV || system == SMS_SYSTEM_MSX1;
}

/** @brief The video standard and region of the console. */
typedef enum sms_region {
    SMS_REGION_NTSC_U = 0,
    SMS_REGION_NTSC_J = 1,
    SMS_REGION_PAL = 2,
} sms_region;

/** @brief CPU clock numerator for wall time/audio (one third of the VDP rate). */
static inline uint32_t sms_cpu_hz_numerator(sms_region region)
{
    return (region == SMS_REGION_PAL ? SMS_VDP_PAL_HZ : SMS_VDP_NTSC_HZ_NUMERATOR) / 3u;
}

/** @brief Common CPU and VDP clock denominator for wall time/audio. */
static inline uint32_t sms_hz_denominator(sms_region region)
{
    return region == SMS_REGION_PAL ? 1u : SMS_NTSC_HZ_DENOMINATOR;
}

/** @brief The cartridge's bank hardware. */
typedef enum sms_mapper {
    /** @brief The Sega mapper (registers at 0xFFFC-0xFFFF), which also runs a cartridge of 48 KiB or less as it is. */
    SMS_MAPPER_SEGA = 0,
    /** @brief The Codemasters mapper (writes to 0x0000-0x3FFF, 0x4000-0x7FFF and 0x8000-0xBFFF select the banks). */
    SMS_MAPPER_CODEMASTERS = 1,
    /** @brief The Korean mapper (writes to 0xA000-0xBFFF select the bank at 0x8000). */
    SMS_MAPPER_KOREA = 2,
    /** @brief No cartridge: the image is the console's BIOS, banked at 0xFFFD to 0xFFFF and enabled by the memory control port. */
    SMS_MAPPER_BIOS = 3,
    /**
     * @brief The ColecoVision MegaCart: the last 16 KiB bank fixed at 0x8000, and a read of 0xFFC0-0xFFFF selects
     * the bank at 0xC000 (and returns its number). On a ColecoVision every other mapper is the plain 32 KiB board.
     */
    SMS_MAPPER_MEGACART = 4,
    /** @brief MSX ASCII8: four 8 KiB banks at 0x4000-0xBFFF, registers at 0x6000, 0x6800, 0x7000 and 0x7800. */
    SMS_MAPPER_ASCII8 = 5,
    /** @brief MSX ASCII16: two 16 KiB banks at 0x4000 and 0x8000, registers at 0x6000-0x6FFF and 0x7000-0xBFFF. */
    SMS_MAPPER_ASCII16 = 6,
    /** @brief MSX Konami: 8 KiB banks, the first fixed to bank 0, registers at 0x6000, 0x8000 and 0xA000. */
    SMS_MAPPER_KONAMI = 7,
    /**
     * @brief MSX Konami SCC: four 8 KiB banks, registers at 0x5000, 0x7000, 0x9000 and 0xB000. The SCC sound chip is
     * not there yet: its window (0x9800-0x98FF with bank 0x3F at 0x8000) reads the ROM and ignores writes.
     */
    SMS_MAPPER_KONAMI_SCC = 8,
    /**
     * @brief MSX ASCII8 with 8 KiB of battery SRAM: the ASCII8 board, and a bank register value with the bit just
     * above the ROM's bank count (0x10 for 128 KiB, 0x20 for 256 KiB) maps the SRAM at that 8 KiB window; it reads
     * everywhere and takes writes at 0x8000-0xBFFF only.
     */
    SMS_MAPPER_ASCII8_SRAM = 9,
    /**
     * @brief MSX ASCII16 with 2 KiB of battery SRAM: the ASCII16 board with registers at 0x6000-0x67FF and
     * 0x7000-0x77FF, and a value with bit 4 maps the SRAM (mirrored through the 16 KiB window); it reads in both
     * windows and takes writes at 0x8000-0xBFFF only.
     */
    SMS_MAPPER_ASCII16_SRAM = 10,
    /** @brief Master System Korean 8 KiB banking, controlled at 0x0000-0x0003. */
    SMS_MAPPER_KOREA_MSX = 11,
    /** @brief Korean 8 KiB banking with the last page fixed at 0x0000-0x1FFF. */
    SMS_MAPPER_NEMESIS = 12,
} sms_mapper;

/** @brief Bits of an input mask: one per button, set while it is held. */
enum {
    SMS_BUTTON_UP = 1u << 0,
    SMS_BUTTON_DOWN = 1u << 1,
    SMS_BUTTON_LEFT = 1u << 2,
    SMS_BUTTON_RIGHT = 1u << 3,
    SMS_BUTTON_1 = 1u << 4,
    SMS_BUTTON_2 = 1u << 5,
    /** @brief Start on a Game Gear, the Pause button on a Master System. */
    SMS_BUTTON_START = 1u << 6,
    /** @brief The Reset button of a Master System. */
    SMS_BUTTON_RESET = 1u << 7,
};

/**
 * @brief Bits of a ColecoVision input mask, for controller 1. The stick uses the SMS_BUTTON_UP, DOWN, LEFT and RIGHT
 * bits; the keypad bits sit above the 8 bits of the other consoles.
 */
enum {
    /** @brief The left fire button, read in joystick mode. */
    SMS_CV_FIRE_LEFT = SMS_BUTTON_1,
    /** @brief The right fire button, read in keypad mode. */
    SMS_CV_FIRE_RIGHT = SMS_BUTTON_2,
    SMS_CV_KEY_0 = 1u << 8,
    SMS_CV_KEY_1 = 1u << 9,
    SMS_CV_KEY_2 = 1u << 10,
    SMS_CV_KEY_3 = 1u << 11,
    SMS_CV_KEY_4 = 1u << 12,
    SMS_CV_KEY_5 = 1u << 13,
    SMS_CV_KEY_6 = 1u << 14,
    SMS_CV_KEY_7 = 1u << 15,
    SMS_CV_KEY_8 = 1u << 16,
    SMS_CV_KEY_9 = 1u << 17,
    SMS_CV_KEY_STAR = 1u << 18,
    SMS_CV_KEY_POUND = 1u << 19,
    /** @brief Controller 2's stick and fire buttons, in the order and meaning of controller 1's SMS_BUTTON_UP to SMS_BUTTON_2 shifted up by SMS_CV_P2_SHIFT. */
    SMS_CV_P2_UP = 1u << 20,
    SMS_CV_P2_DOWN = 1u << 21,
    SMS_CV_P2_LEFT = 1u << 22,
    SMS_CV_P2_RIGHT = 1u << 23,
    SMS_CV_P2_FIRE_LEFT = 1u << 24,
    SMS_CV_P2_FIRE_RIGHT = 1u << 25,
};

/** @brief The shift from controller 1's stick and fire bits to controller 2's. */
#define SMS_CV_P2_SHIFT 20u

/** @brief The CPU's T-states before the VDP work of a count is visible: the clock steps of ares. */
typedef struct sms_clock {
    uint64_t cpu_step;
    uint64_t vdp_step;
    /** @brief A base point: T-state c0 is the time of VDP count q0 plus r0 / vdp_step. */
    uint64_t c0;
    uint64_t q0;
    uint64_t r0;
} sms_clock;

/** @brief Gamepad direction latches: opposite directions held together keep the earlier one. */
typedef struct sms_pad {
    bool up, down, left, right;
    bool y_hold, x_hold;
} sms_pad;

/** @brief Gives the buttons held now (SMS_BUTTON_* bits), for a machine without an input script. */
typedef uint32_t sms_input_fn(void *user);

/** @brief Called at each frame edge with the number of the frame that just completed (0 for the first). */
typedef void sms_frame_fn(void *user, uint64_t frame);

/** @brief The machine. */
typedef struct sms {
    sms_system system;
    sms_region region;
    sms_mapper mapper;
    bool genesis_slot;

    /** @brief The ROM, padded to a power of two the way ares mirrors it. */
    uint8_t *rom;
    uint32_t rom_mask;
    /** @brief The ROM's size before mirroring. */
    uint32_t rom_size;
    uint8_t ram[0x2000];
    /** @brief The cartridge RAM: 32 KiB on the Sega mapper, 8 KiB on the Codemasters one. */
#if defined(__clang__) && !defined(RL_SMS_CART_STORAGE)
    __attribute__((unavailable("use the mapped cartridge accessors")))
#endif
    uint8_t cart_ram[0x8000];
    uint32_t cart_ram_mask;
    bool cart_ram_dirty;

    /** @brief Sega mapper registers. */
    uint8_t bank[3];
    /** @brief Korean 8 KiB bank selectors for the four switchable windows. */
    uint8_t korea8_bank[4];
    uint8_t bank_upper;
    uint8_t bank_shift;
    bool ram_bank2_select;
    bool ram_bank2;
    bool ram_bank3;
    /** @brief Codemasters: cartridge RAM at 0xA000. */
    bool cm_ram;

    /** @brief The ColecoVision's BIOS image (0xFF past the image given). */
    uint8_t bios[0x2000];
    /** @brief The MegaCart's bank at 0xC000. */
    uint32_t cv_bank;
    /** @brief The ColecoVision controllers' mode: the keypad (port 0x80) or the joystick (port 0xC0). */
    bool cv_joystick;
    /** @brief The MSX1's slots, BIOS, RAM, cartridges, PPI and AY (SMS_SYSTEM_MSX1 only). */
    sms_msx msx;
    /** @brief The level of the ColecoVision's NMI input (the VDP's interrupt output) at the last catch-up. */
    bool nmi_line;

    /** @brief The memory control port (0x3E). */
    bool io_enable, bios_enable, ram_enable, card_enable, cart_enable, exp_enable;
    /** @brief Pull-up on the data bus: 0xFF on a Master System II and a Game Gear. */
    uint8_t pullup;

    /** @brief The I/O control port (0x3F): TR and TH directions and levels of each controller port. */
    bool tr_dir[2], th_dir[2], tr_level[2], th_level[2];
    sms_pad pad;
    /** @brief The direction latches of ColecoVision controller 2. */
    sms_pad pad2;
    /** @brief The Game Gear's serial and parallel port registers. */
    uint8_t gg_parallel, gg_direction, gg_transmit, gg_receive, gg_serial;
    bool gg_nmi_enable;

    /** @brief The buttons of the current frame, and the values the console's own buttons last read. */
    uint32_t buttons;
    bool start_value, reset_value;
    /** @brief The input script: the mask of frame n is inputs[n]; frames past the end use the last one. */
    const uint32_t *inputs;
    size_t input_count;
    /** @brief With no input script: read at power on and at each frame edge. */
    sms_input_fn *input;
    void *input_user;

    sms_vdp vdp;
    /** @brief The SG-1000's video chip, in place of vdp. */
    sms_tms tms;
    sms_psg psg;
    /** @brief The FM unit, present on a Japanese Master System (fm). */
    sms_ym2413 fm_chip;
    bool fm;
    /** @brief The audio control port (0xF2): the PSG and the FM unit muted. */
    bool psg_mute, fm_mute;
    sms_clock clock;

    /** @brief The NMI edge latched and not yet taken. */
    bool nmi;
    /** @brief T-states since power on at the current instruction boundary. */
    uint64_t cycles;
    /** @brief The earliest T-state at which the interrupt line or a frame edge may change on its own. */
    uint64_t event_cycle;
    /** @brief Frames completed. */
    uint64_t frames;
    /** @brief The VDP count of the next frame edge (the start of line 240). */
    uint64_t frame_pos;

    /** @brief The picture of the last completed frame, SMS_VDP_W wide, and its lines. */
    uint16_t picture[SMS_VDP_W * SMS_VDP_H];
    uint32_t picture_lines;

    sms_frame_fn *on_frame;
    void *user;
} sms;

/** @brief The settings of sms_init. */
typedef struct sms_config {
    sms_system system;
    sms_region region;
    sms_mapper mapper;
    /**
     * @brief The BIOS image supplied by the user (copied): the ColecoVision's (at most 8 KiB) or the MSX1's (at most
     * 32 KiB, in slot 0); unused on other systems. The machine never carries a BIOS of its own.
     */
    const uint8_t *bios;
    size_t bios_len;
    /** @brief The MSX1's settings; unused on other systems. */
    sms_msx_config msx;
    bool genesis_slot;
    uint8_t vdp_revision;
} sms_config;

/** @brief Powers the machine on with the ROM rom (copied, mirrored to a power of two). Returns 0, or -1 when out of memory. */
int sms_init(sms *m, const sms_config *cfg, const uint8_t *rom, size_t rom_len);
/** @brief Frees the ROM copy. */
void sms_free(sms *m);

/** @brief A memory read at T-state now. */
uint8_t sms_read(sms *m, uint16_t addr, uint64_t now);
/** @brief A memory write at T-state now. */
void sms_write(sms *m, uint16_t addr, uint8_t data, uint64_t now);
/** @brief The byte at addr with no side effects, for reports and code checks. */
uint8_t sms_peek(const sms *m, uint16_t addr);
/** @brief A port read at T-state now (the end of the CPU's I/O cycle). */
uint8_t sms_in(sms *m, uint16_t port, uint64_t now);
/** @brief A port write at T-state now. */
void sms_out(sms *m, uint16_t port, uint8_t data, uint64_t now);

/** @brief Brings the VDP and the frame edges up to T-state now. */
void sms_catch_up(sms *m, uint64_t now);
/**
 * @brief Whether the maskable interrupt input is asserted at T-state now (the machine is caught up first); never on a
 * ColecoVision. On an MSX1 it is the TMS9918A's interrupt output (the BIOS runs IM 1).
 */
bool sms_int_line(sms *m, uint64_t now);
/** @brief The Korean 8 KiB page visible at an address, or -1 when none is mapped. */
int32_t sms_korea8_page(const sms *m, uint16_t addr);
/**
 * @brief The 16 KiB ROM bank the CPU sees in slot s (0 to 2, and 3 on a ColecoVision) for code, or -1 when the slot
 * shows RAM, the ColecoVision's BIOS or nothing. On an MSX1, s is a page (0 to 3) and the bank is the cartridge's in
 * slot 1 when both 8 KiB halves show one aligned 16 KiB bank of it; sms_msx_page_view tells the whole view.
 */
int32_t sms_slot_bank(const sms *m, unsigned slot);
/** @brief The VDP count whose work is visible at T-state now. */
uint64_t sms_vdp_count(sms *m, uint64_t now);
/** @brief The first T-state at which the VDP work of count p is visible. */
uint64_t sms_cycle_of(sms *m, uint64_t p);

/** @brief The picture size the console shows: 256 by the VDP's lines, or the Game Gear's 160x144 window. */
void sms_screen(const sms *m, uint32_t *w, uint32_t *h);
/** @brief Copies the visible picture of the last completed frame (sms_screen) as VDP colours. */
void sms_picture(const sms *m, uint16_t *out);
/** @brief The colour of a VDP colour value as 8-bit RGB. */
void sms_rgb(const sms *m, uint16_t color, uint8_t rgb[3]);

/**
 * @brief The game's id: the product code in the header at 0x7FF0 ("TMR SEGA"), its BCD digits at
 * 0x7FFC and 0x7FFD and the high digit in 0x7FFE, as gg-<code> for Game Gear or sms-<code>
 * otherwise; false without the header. The launcher retains sms-<code> for existing settings.
 */
bool rl_sms_game_id(sms_system system, const uint8_t *rom, size_t len, char *out, size_t size);
uint64_t sms_rom_hash(const uint8_t *rom, size_t len);
/** @brief The old shared id, only for a cartridge with a Game Gear region code. */
bool sms_legacy_gg_id(const uint8_t *rom, size_t len, char *out, size_t size);

#endif
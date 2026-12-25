/**
 * @file odyssey2.h
 * @brief The Magnavox Odyssey 2 / Philips Videopac machine around the 8048:
 * program space (the internal BIOS and the cartridge windows), the external
 * data bus decoded by P1 (the 8244/8245, the 128-byte RAM, the cartridge),
 * the P1 and P2 latches, the keyboard and joystick scan through P2 and BUS,
 * T1 as the chip's blank signal, the chip's interrupt on the INT pin, and
 * the MCS-48 runtime's bus and interrupt hooks.
 *
 * Time is in 8048 machine cycles (rl_ctx.time: 15 oscillator clocks; the
 * NTSC console's 8048 runs at 5.3693175 MHz, the PAL one's at 5.911492 MHz)
 * from power on. One cycle is exactly O2_PX_NTSC (20) or O2_PX_PAL (18)
 * pixel clocks of the video chip, so beam positions are whole numbers of
 * pixels at every cycle. The machine is lazy: odyssey2_catch_up runs the
 * chip to a cycle and odyssey2_next_event gives the first cycle at which
 * its interrupt or a frame edge may change on its own.
 *
 * The memory window is the MCS-48 window (RL_MCS48_WINDOW): program space
 * at 0 (the user's 1 KiB BIOS at 0x0000-0x03FF, never shipped, and the
 * cartridge at 0x0400-0x0FFF, refilled when a P1 write changes the page)
 * and internal RAM at RL_MCS48_RAM.
 *
 * The external data bus as MAME's odyssey2.cpp wires it: a read ANDs the
 * cartridge, the RAM (P1 bit 4 low and A7 low) and the chip (P1 bits 3 and
 * 6 low); a write reaches the cartridge and the RAM while P1 bit 6 is low
 * and the chip while P1 bit 3 is low. With P1 bit 2 low, P2 bits 0-2 select
 * a keyboard row (a 74156 decoder) whose lowest pressed key's number comes
 * back on P2 bits 5-7 with bit 4 low (a 74148 encoder), and rows 0 and 1
 * also select the left and right joystick on BUS: one select line serves a
 * keyboard row and a joystick at once. P1 bit 7 low lights the picture
 * (the chip's luminance input).
 *
 * The Videopac+ chips (the 8243 on P2 and PROG, the EF9340/EF9341 on P1
 * bit 5) and the voice module (on the cartridge slot) are not here yet: the
 * P1 bit 5 select and the PROG callback are the places they plug in.
 */
#ifndef RELIFT_ODYSSEY2_H
#define RELIFT_ODYSSEY2_H

#include <relift/mcs48/hook.h>
#include <relift/ports.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cart.h"
#include "mcs48.h"
#include "vdc.h"

/** @brief The internal BIOS ROM. */
#define O2_BIOS_SIZE 0x400u
/** @brief Bytes of external RAM. */
#define O2_RAM_SIZE 0x80u
/** @brief Pixel clocks per 8048 machine cycle on the NTSC console. */
#define O2_PX_NTSC 20u
/** @brief Pixel clocks per 8048 machine cycle on the PAL console. */
#define O2_PX_PAL 18u

/** @brief Joystick lines, as the BUS bits a pressed line pulls low. */
enum o2_stick {
    O2_UP = 0x01,
    O2_RIGHT = 0x02,
    O2_DOWN = 0x04,
    O2_LEFT = 0x08,
    O2_FIRE = 0x10
};

/** @brief The console's video standard. */
typedef enum o2_region {
    O2_NTSC = 0,
    O2_PAL
} o2_region;

/** @brief The machine. */
typedef struct odyssey2 {
    o2_region region;
    /** @brief Pixel clocks per machine cycle. */
    uint32_t ppc;
    /** @brief The machine cycle rate as hz_num / hz_den Hz. */
    uint64_t hz_num, hz_den;
    uint8_t *mem;
    o2_cart cart;
    o2_vdc vdc;
    uint8_t ram[O2_RAM_SIZE];
    uint8_t p1, p2;
    /** @brief Pressed keys: bit k of row r is key 8r+k (the 74156 rows). */
    uint8_t keys[8];
    /** @brief Pressed joystick lines (enum o2_stick): 0 the left (select 0), 1 the right (select 1). */
    uint8_t sticks[2];
    /** @brief The cycle the machine has run to. */
    uint64_t now;
    rl_mcs48_bus bus;
    rl_mcs48_ints ints;
} odyssey2;

/**
 * @brief Power on. mem is the MCS-48 window; bios the user's O2_BIOS_SIZE
 * bytes; charset the chip's 512-byte character ROM (kept by pointer); rom
 * the cartridge image (kept by pointer). Returns 0, or -1 for a BIOS,
 * character ROM or image the board does not take.
 */
int odyssey2_init(odyssey2 *m, uint8_t *mem, const uint8_t *bios, size_t bios_len, const uint8_t *charset,
                  const uint8_t *rom, size_t rom_len, o2_board board, o2_region region, uint32_t audio_rate);
/** @brief Runs the video chip to machine cycle now. */
void odyssey2_catch_up(odyssey2 *m, uint64_t now);
/** @brief The first cycle after m->now at which the chip's interrupt or a frame edge may change on its own. */
uint64_t odyssey2_next_event(const odyssey2 *m);
/** @brief The cycle frame k of the video chip starts at (rounded up). */
uint64_t odyssey2_frame_start(const odyssey2 *m, uint64_t k);
/** @brief MOVX A,@Rr at cycle now. */
uint8_t odyssey2_movx_read(odyssey2 *m, uint8_t addr, uint64_t now);
/** @brief MOVX @Rr,A at cycle now. */
void odyssey2_movx_write(odyssey2 *m, uint8_t addr, uint8_t value, uint64_t now);
/** @brief The pins of port (0 BUS, 1 P1, 2 P2) at cycle now. */
uint8_t odyssey2_port_in(odyssey2 *m, unsigned port, uint64_t now);
/** @brief The latch the CPU drives on port (0 BUS, 1 P1, 2 P2) at cycle now. */
void odyssey2_port_out(odyssey2 *m, unsigned port, uint8_t value, uint64_t now);
/** @brief The level of T0 (pin 0) or T1 (pin 1) at cycle now. */
uint8_t odyssey2_test(odyssey2 *m, unsigned pin, uint64_t now);
/** @brief The INT pin: nonzero while the chip asserts its interrupt. */
bool odyssey2_int_pin(const odyssey2 *m);
/** @brief Catches up to now, then sets the pressed keys (8 rows) and joysticks. */
void odyssey2_set_input(odyssey2 *m, uint64_t now, const uint8_t keys[8], uint8_t left, uint8_t right);
/** @brief The bus for rl_mcs48_bus_map. */
const rl_mcs48_bus *odyssey2_bus(const odyssey2 *m);
/** @brief The interrupt input for rl_mcs48_attach. */
const rl_mcs48_ints *odyssey2_ints(const odyssey2 *m);
/** @brief Draws the last finished frame (O2_VDC_WIDTH x O2_VDC_HEIGHT) as 0x00RRGGBB, stride pixels per row. */
void odyssey2_render(const odyssey2 *m, uint32_t *out, uint32_t stride);
/** @brief Catches up to now and takes up to max stereo frames at the audio rate; returns how many. */
size_t odyssey2_audio_take(odyssey2 *m, uint64_t now, int16_t *out, size_t max);

/** @brief The native ports: the keyboard and the two joysticks; declare them with rl_ports_declare. */
extern const rl_port_decl odyssey2_ports[];
/** @brief Number of entries of odyssey2_ports. */
extern const uint32_t odyssey2_ports_count;
/** @brief Reads odyssey2_ports through relift's input layer and sets the machine's input at now. */
void odyssey2_poll_ports(odyssey2 *m, uint64_t now);

#endif

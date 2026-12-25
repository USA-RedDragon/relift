/**
 * @file channelf.h
 * @brief The Fairchild Channel F machine around the F8: the memory map, the
 * console's I/O ports (buttons, hand controllers, the VRAM write latches and
 * the tone bits), the cartridge boards with their 3853 SMI or 2102 bit RAM,
 * the frame clock and the F8 runtime's bus and interrupt hooks.
 *
 * Time is in CPU clocks (rl_ctx.time: 1.7897725 MHz on NTSC consoles,
 * 2 MHz on the first PAL ones) from power on. The machine is lazy:
 * channelf_catch_up advances the frame clock, the 3853 and the tone
 * generator to a clock, and channelf_next_event gives the first clock at
 * which a frame edge or the 3853's request may change on its own.
 *
 * The memory window holds the 64 KiB bus as host memory: the BIOS PSUs at
 * 0x0000-0x07FF (bytes the user supplies, never shipped), the cartridge ROM
 * from 0x0800 (the multicart's current 8 KiB bank), the 3853 boards' RAM at
 * 0x2800-0x2FFF, and 0xFF (open bus) everywhere else. Reads are direct;
 * writes go through channelf_mem_write so ROM stays intact and a write to
 * 0x3000 loads the multicart's bank register (channelf_is_device says
 * which writes are device accesses).
 *
 * The ports, as the F8 runtime's bus (channelf_bus) serves them: 0 the
 * console buttons in (TIME, MODE, HOLD, START in bits 0-3), out bit 5 the
 * VRAM write strobe and bit 6 the controller disable; 1 the right
 * controller in, out the pixel colour in bits 6-7; 4 the left controller
 * in, out the column; 5 out the row and the tone in bits 6-7; 0x0C-0x0F the
 * 3853 (vector high, vector low, interrupt control, timer) on boards that
 * have one; 0x20/0x21 or 0x24/0x25 the 2102. The pins carry the complement
 * of a latch, and a pressed control pulls its pin low, so a read gives
 * ~(latch | pressed): a game that writes 0 sees released controls as 1.
 * Relift's own code from the public hardware notes (Sean Riddle's Channel F
 * pages, the veswiki port pages).
 */
#ifndef RELIFT_CHANNELF_H
#define RELIFT_CHANNELF_H

#include <relift/f8/hook.h>
#include <relift/ports.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cart.h"
#include "f3853.h"
#include "f8.h"
#include "tone.h"
#include "video.h"

/** @brief The guest bytes of the memory window (the F8 window is RL_F8_WINDOW). */
#define CHANNELF_MEM_SIZE 0x10000u
/** @brief The two BIOS PSUs. */
#define CHANNELF_BIOS_SIZE 0x0800u
/** @brief The largest plain ROM: 0x0800 to the top of the bus. */
#define CHANNELF_ROM_MAX 0xF800u
/** @brief The largest ROM on a 3853 RAM board (below the RAM at 0x2800). */
#define CHANNELF_ROM3853_MAX 0x2000u
/** @brief No event. */
#define CHANNELF_NEVER UINT64_MAX

/** @brief Console buttons, as port 0 bits. */
enum channelf_button {
    CHANNELF_TIME = 0x01,
    CHANNELF_MODE = 0x02,
    CHANNELF_HOLD = 0x04,
    CHANNELF_START = 0x08
};

/** @brief Hand controller lines, as port 1 and port 4 bits. */
enum channelf_stick {
    CHANNELF_RIGHT = 0x01,
    CHANNELF_LEFT = 0x02,
    CHANNELF_BACK = 0x04,
    CHANNELF_FORWARD = 0x08,
    CHANNELF_TWIST_CCW = 0x10,
    CHANNELF_TWIST_CW = 0x20,
    CHANNELF_PULL = 0x40,
    CHANNELF_PUSH = 0x80
};

/** @brief The console's video standard. */
typedef enum channelf_region {
    CHANNELF_NTSC = 0,
    CHANNELF_PAL
} channelf_region;

/** @brief The machine. */
typedef struct channelf {
    channelf_board board;
    channelf_region region;
    /** @brief The CPU clock as hz_num / hz_den Hz and the frame rate. */
    uint64_t hz_num, hz_den;
    uint32_t fps;
    uint8_t *mem;
    const uint8_t *rom;
    size_t rom_len;
    uint8_t bank;
    /** @brief The output latches of ports 0, 1, 4 and 5. */
    uint8_t p0, p1, p4, p5;
    /** @brief Pressed controls: console buttons, right (port 1) and left (port 4) controllers. */
    uint8_t buttons, right, left;
    f3853 smi;
    channelf_2102 bitram;
    channelf_video video;
    channelf_tone tone;
    /** @brief The clock the machine has run to. */
    uint64_t now;
    /** @brief Frame edges passed. */
    uint64_t frames;
    rl_f8_bus bus;
    rl_f8_ints ints;
} channelf;

/**
 * @brief Power on. mem is the F8 window (at least CHANNELF_MEM_SIZE bytes);
 * bios the user's CHANNELF_BIOS_SIZE bytes; rom the cartridge image, kept by
 * pointer for the multicart. Returns 0, or -1 for a BIOS or image whose
 * size the board does not take.
 */
int channelf_init(channelf *m, uint8_t *mem, const uint8_t *bios, size_t bios_len, const uint8_t *rom, size_t rom_len,
                  channelf_board board, channelf_region region, uint32_t audio_rate);
/** @brief The clock frame k starts at. */
uint64_t channelf_frame_start(const channelf *m, uint64_t k);
/** @brief Advances the frame clock, the 3853 and the tone generator to clock now. */
void channelf_catch_up(channelf *m, uint64_t now);
/** @brief The first clock after m->now at which a frame edge or the 3853's request may change on its own. */
uint64_t channelf_next_event(const channelf *m);
/** @brief Whether a guest write to addr is a device access (anything but the 3853 boards' RAM). */
bool channelf_is_device(const channelf *m, uint16_t addr);
/** @brief A guest read of addr. */
uint8_t channelf_mem_read(const channelf *m, uint16_t addr);
/** @brief A guest write of addr at clock now. */
void channelf_mem_write(channelf *m, uint16_t addr, uint8_t value, uint64_t now);
/** @brief IN or INS of port at clock now. */
uint8_t channelf_port_in(channelf *m, uint8_t port, uint64_t now);
/** @brief OUT or OUTS of port at clock now. */
void channelf_port_out(channelf *m, uint8_t port, uint8_t value, uint64_t now);
/** @brief Catches up to now, then sets the pressed controls (enum channelf_button and enum channelf_stick bits). */
void channelf_set_input(channelf *m, uint64_t now, uint8_t buttons, uint8_t right, uint8_t left);
/** @brief INT REQ as the F8 layer sees it. */
bool channelf_int_req(const channelf *m);
/** @brief The bus for rl_f8_bus_map. */
const rl_f8_bus *channelf_bus(const channelf *m);
/** @brief The interrupt input for rl_f8_attach. */
const rl_f8_ints *channelf_ints(const channelf *m);
/** @brief Draws the visible 102 x 58 window as 0x00RRGGBB, stride pixels per row. */
void channelf_render(const channelf *m, uint32_t *out, uint32_t stride);
/** @brief Catches up to now and takes up to max stereo frames at the audio rate; returns how many. */
size_t channelf_audio_take(channelf *m, uint64_t now, int16_t *out, size_t max);

/** @brief The native ports: the console buttons and the two hand controllers; declare them with rl_ports_declare. */
extern const rl_port_decl channelf_ports[];
/** @brief Number of entries of channelf_ports. */
extern const uint32_t channelf_ports_count;
/** @brief Reads channelf_ports through relift's input layer and sets the machine's controls at now. */
void channelf_poll_ports(channelf *m, uint64_t now);

#endif

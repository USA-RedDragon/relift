/**
 * @file ngp.h
 * @brief The Neo Geo Pocket and Pocket Color machine around the TLCS-900/H:
 * the 24-bit memory map, the internal I/O at 0x00-0xFF (8-bit timers 0 to 3
 * with the prescaler and the TO1 and TO3 flip-flops, the interrupt
 * controller's sources and levels, serial as a stub, the ADC with the
 * battery, the RTC, the watchdog, the clock gear, the joypad and the sound
 * CPU's control), the cartridge flash, the K1GE or K2GE, the T6W28 with its
 * DACs and the Z80 side's bus.
 *
 * Time is in system clocks (6.144 MHz) from power on, the clock the timers,
 * the video chip and the sound chip count in. The CPU runs at the system
 * clock shifted right by the clock gear (ngp.gear, I/O 0x80). The machine is
 * lazy: ngp_catch_up advances every device to a clock, and ngp_next_event
 * gives the first clock at which an interrupt source or a frame edge may
 * change on its own, so a scheduler can wake at it.
 *
 * The memory window holds the 16 MiB bus as host memory: work RAM at
 * 0x4000, the RAM shared with the Z80 at 0x7000, the flash chips at 0x200000
 * and 0x800000 and the BIOS area at 0xFF0000 are read there directly. Only
 * the I/O page, the video chip and writes to the flash and the BIOS area are
 * device accesses (ngp_bus_read, ngp_bus_write; ngp_is_device says which).
 *
 * The chip selects keep the layout the BIOS sets (ares cpu/memory.cpp):
 * CS0 is chip 0 at 0x200000, CS1 chip 1 at 0x800000. Writes to the chip
 * select registers are kept but do not move them.
 */
#ifndef RELIFT_NGP_H
#define RELIFT_NGP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "flash.h"
#include "kge.h"
#include "t6w28.h"

/** @brief The system clock in Hz. */
#define NGP_HZ 6144000u
/** @brief The Z80's clock in Hz: half the system clock. */
#define NGP_Z80_HZ 3072000u
/** @brief The size of the memory window the machine works in: the 24-bit bus and room for a 4-byte read at its end. */
#define NGP_MEM_SIZE (0x1000000u + 16u)
/** @brief The pages of ngp.speed: one per 256 bytes of the 24-bit bus. */
#define NGP_SPEED_PAGES 0x10000u
/** @brief ngp.speed: the page has a 16-bit bus (RL_TLCS900H_BUS_WORD). */
#define NGP_BUS_WORD 0x80u
/** @brief The chip selects CS0 to CS3 and CSX (BEXCS). */
#define NGP_CHIP_SELECTS 5u

#define NGP_RAM_BASE 0x4000u
#define NGP_RAM_SIZE 0x3000u
#define NGP_SHARED_BASE 0x7000u
#define NGP_SHARED_SIZE 0x1000u
#define NGP_KGE_BASE 0x8000u
#define NGP_KGE_SIZE 0x4000u
#define NGP_CART0_BASE 0x200000u
#define NGP_CART1_BASE 0x800000u
#define NGP_BIOS_BASE 0xFF0000u
#define NGP_BIOS_SIZE 0x10000u

/** @brief The interrupt sources, in the order ares polls them: of two at one level the later is taken. */
typedef enum ngp_int_id {
    NGP_INTTC3 = 0,
    NGP_INTTC2,
    NGP_INTTC1,
    NGP_INTTC0,
    NGP_INTAD,
    NGP_INTTX1,
    NGP_INTRX1,
    NGP_INTTX0,
    NGP_INTRX0,
    NGP_INTTR7,
    NGP_INTTR6,
    NGP_INTTR5,
    NGP_INTTR4,
    NGP_INTT3,
    NGP_INTT2,
    NGP_INTT1,
    NGP_INTT0,
    NGP_INT7,
    NGP_INT6,
    NGP_INT5,
    NGP_INT4,
    NGP_INT0,
    NGP_INTWD,
    NGP_NMI,
    NGP_INT_COUNT
} ngp_int_id;

/** @brief One interrupt source as ares models it: the input line, its trigger and the request. */
typedef struct ngp_int {
    uint8_t vector;
    bool dma_allowed;
    bool enable;
    bool maskable;
    uint8_t priority;
    bool line;
    bool pending;
    bool level_high;
    bool level_low;
    bool edge_rising;
    bool edge_falling;
} ngp_int;

/** @brief One pending request as the CPU layer takes it. */
typedef struct ngp_request {
    uint8_t vector;
    uint8_t level;
    bool nmi;
    bool no_dma;
} ngp_request;

/** @brief An 8-bit timer. */
typedef struct ngp_timer {
    bool enable;
    uint8_t mode;
    uint8_t counter;
    uint8_t compare;
} ngp_timer;

/** @brief A timer pair's mode, PWM width and double buffer. */
typedef struct ngp_timer_pair {
    uint8_t mode;
    uint8_t pwm;
    bool buffer_enable;
    uint8_t buffer;
} ngp_timer_pair;

/** @brief A timer flip-flop (FF1 or FF3). */
typedef struct ngp_flipflop {
    bool source;
    bool invert;
    bool output;
} ngp_flipflop;

/** @brief The RTC registers, BCD. */
typedef struct ngp_rtc {
    bool enable;
    uint8_t year, month, day, hour, minute, second, weekday;
    uint64_t counter;
} ngp_rtc;

/** @brief Buttons of an input mask. */
enum {
    NGP_BUTTON_UP = 1u << 0,
    NGP_BUTTON_DOWN = 1u << 1,
    NGP_BUTTON_LEFT = 1u << 2,
    NGP_BUTTON_RIGHT = 1u << 3,
    NGP_BUTTON_A = 1u << 4,
    NGP_BUTTON_B = 1u << 5,
    NGP_BUTTON_OPTION = 1u << 6,
    NGP_BUTTON_POWER = 1u << 8,
};

/**
 * @brief The sound CPU, driven by the machine: a lifted Z80 bound to its own
 * scheduler clock, or a test's model. The machine calls run to bring it up to
 * a system clock (its clock is that over 2); reset when the main CPU turns it
 * on (I/O 0xB9 = 0x55); nmi on a write to I/O 0xBA; irq with the level of its
 * interrupt input (TO3 sets it, a Z80 OUT to port 0xFF clears it). The Z80
 * reaches the machine through ngp_z80_read, ngp_z80_write, ngp_z80_in and
 * ngp_z80_out; its RAM at 0x0000-0x0FFF is the window at NGP_SHARED_BASE.
 */
typedef struct ngp_z80_driver {
    void *user;
    void (*run)(void *user, uint64_t until);
    void (*reset)(void *user, uint64_t now);
    void (*nmi)(void *user, uint64_t now);
    void (*irq)(void *user, bool level, uint64_t now);
} ngp_z80_driver;

/** @brief Called when a source, its enable or level or a micro-DMA start vector changed: the CPU layer looks again. */
typedef void ngp_irq_fn(void *user);
/** @brief Called when the main CPU writes DMAnV (I/O 0x7C-0x7F): channel ch's start vector, 0 when off. */
typedef void ngp_dmav_fn(void *user, unsigned ch, uint8_t vector);
/** @brief Called when the clock gear changes: the CPU now runs at NGP_HZ >> gear. */
typedef void ngp_gear_fn(void *user, unsigned gear);
/** @brief Called at each frame edge (the video chip's frame line) with the number of the frame that ended. */
typedef void ngp_frame_fn(void *user, uint64_t frame);
/** @brief Gives the buttons held now (NGP_BUTTON_* bits). */
typedef uint32_t ngp_input_fn(void *user);

/** @brief The machine. */
typedef struct ngp {
    /** @brief The bus window (NGP_MEM_SIZE bytes), owned by the caller. */
    uint8_t *mem;
    bool color;
    ngp_kge kge;
    ngp_t6w28 psg;
    ngp_flash flash[2];

    ngp_int ints[NGP_INT_COUNT];
    uint8_t dmav[4];

    bool prescaler_enable;
    uint32_t prescaler;
    ngp_timer t[4];
    ngp_timer_pair t01, t23;
    ngp_flipflop ff1, ff3;
    bool ti0, to1, to3;

    struct {
        uint32_t counter;
        uint8_t channel;
        bool speed, scan, repeat, busy, end;
        uint16_t result[4];
    } adc;
    ngp_rtc rtc;
    struct {
        uint64_t counter;
        bool enable, drive, reset, warmup;
        uint8_t standby, frequency;
        uint32_t expired;
    } watchdog;

    /** @brief The clock gear (I/O 0x80 bits 0-2): the CPU runs at NGP_HZ >> gear. */
    uint8_t gear;
    /**
     * @brief The chip selects from B0CS to BEXCS (I/O 0x68 to 0x6C): wait states (0 to 3), a 16-bit bus, enabled and
     * (CS2) the fixed address mode. The BIOS leaves CS0 and CS1 on at the cartridge chips.
     */
    struct {
        uint8_t timing;
        bool word, enable, mode;
    } cs[NGP_CHIP_SELECTS];
    /**
     * @brief The bus speed of each 256-byte page as ares has it (ngp/cpu/memory.cpp): the clocks of one bus cycle,
     * 2 plus 2, 4, 2 or 0 by the wait states, with NGP_BUS_WORD; the TLCS-900/H layer's speed table.
     */
    uint8_t speed[NGP_SPEED_PAGES];
    /** @brief The registers kept as written with no behavior of their own (ports, chip selects, serial, DRAM). */
    uint8_t io[256];
    uint8_t unknown[4];
    bool rts_disable;

    /** @brief The Z80 side: running (I/O 0xB9), the comm byte (0xBC and Z80 0x8000), its IRQ input. */
    bool z80_on;
    uint8_t comm;
    bool z80_irq;
    ngp_z80_driver z80;

    /** @brief The buttons of the current frame and the direction latches. */
    uint32_t buttons;
    bool up, down, left, right, y_hold, x_hold;
    ngp_input_fn *input;
    void *input_user;

    /** @brief The clock every device has been brought to. */
    uint64_t now;
    uint64_t frames;
    ngp_irq_fn *on_irq;
    ngp_dmav_fn *on_dmav;
    ngp_gear_fn *on_gear;
    ngp_frame_fn *on_frame;
    void *user;
} ngp;

/** @brief The settings of ngp_init. */
typedef struct ngp_config {
    /** @brief A Pocket Color (K2GE) rather than the monochrome console. */
    bool color;
    /** @brief The cartridge image: chip 0 takes the first 2 MiB, chip 1 the rest (up to 2 MiB more). */
    const uint8_t *rom;
    size_t rom_len;
    /** @brief The RTC at power on, BCD: year (last two digits), month, day, hour, minute, second, weekday (0 Sunday). */
    uint8_t clock[7];
} ngp_config;

/** @brief Powers on into mem (NGP_MEM_SIZE bytes, cleared here) with the cartridge copied in. Returns 0, or -1 when the image is over 4 MiB. */
int ngp_init(ngp *m, uint8_t *mem, const ngp_config *cfg);

/** @brief Advances every device (timers, ADC, RTC, watchdog, video, sound, the Z80) to clock until. */
void ngp_catch_up(ngp *m, uint64_t until);
/** @brief The first clock after m->now at which a source or a frame edge may change on its own. */
uint64_t ngp_next_event(const ngp *m);

/** @brief True when an access to addr (24-bit) of the direction goes to ngp_bus_read or ngp_bus_write. */
bool ngp_is_device(uint32_t addr, bool write);
/** @brief A device read of one byte at addr at clock now (caught up first). */
uint8_t ngp_bus_read(ngp *m, uint32_t addr, uint64_t now);
/** @brief A device write of one byte at addr at clock now; privileged is the CPU's mode (code in the BIOS area). */
void ngp_bus_write(ngp *m, uint32_t addr, uint8_t data, uint64_t now, bool privileged);
/** @brief An I/O register read at clock now. */
uint8_t ngp_io_read(ngp *m, uint8_t addr, uint64_t now);
/** @brief An I/O register write at clock now. */
void ngp_io_write(ngp *m, uint8_t addr, uint8_t data, uint64_t now);

/** @brief The pending, enabled sources lowest precedence first (ares' poll order) into out; returns the count. */
unsigned ngp_pending(const ngp *m, ngp_request *out, unsigned max);
/** @brief The CPU took vector: each source of that vector clears its request as its trigger says. */
void ngp_ack(ngp *m, uint8_t vector);
/** @brief Micro-DMA channel ch reached its count: its end interrupt (INTTC) is requested and its start vector is off. */
void ngp_dma_end(ngp *m, unsigned ch);
/** @brief Sets a source's input line (ares Interrupt::set): an edge or level of its trigger makes a request. */
void ngp_int_set(ngp *m, ngp_int_id id, bool line);
/** @brief Requests a source as a trigger does. */
void ngp_int_trigger(ngp *m, ngp_int_id id);
/** @brief Clears a source's request. */
void ngp_int_clear(ngp *m, ngp_int_id id);
/** @brief The source whose vector is v, or NGP_INT_COUNT. */
ngp_int_id ngp_int_of(uint8_t vector);

/** @brief A Z80 memory read at system clock now. */
uint8_t ngp_z80_read(ngp *m, uint16_t addr, uint64_t now);
/** @brief A Z80 memory write at system clock now: RAM, the T6W28 ports, the comm byte, INT5 to the main CPU. */
void ngp_z80_write(ngp *m, uint16_t addr, uint8_t data, uint64_t now);
/** @brief A Z80 port read: 0. */
uint8_t ngp_z80_in(ngp *m, uint16_t port, uint64_t now);
/** @brief A Z80 port write: port 0xFF acknowledges its interrupt and lowers INT5. */
void ngp_z80_out(ngp *m, uint16_t port, uint8_t data, uint64_t now);

/** @brief Sets the buttons held from now on, for a machine without an input function. */
void ngp_set_buttons(ngp *m, uint32_t buttons);
/** @brief The power button: held drives the NMI input low (when the NMI is enabled at I/O 0xB3). */
void ngp_power_button(ngp *m, bool held, uint64_t now);

/**
 * @brief The save image of a cartridge: both chips' bytes (chip 0 then chip 1, each its full size), with the
 * blocks programmed, erased or protected since power on or the last ngp_save_clean. Returns the total size; out
 * may be NULL to ask for it.
 */
size_t ngp_save_image(const ngp *m, uint8_t *out, size_t size);
/** @brief The number of dirty blocks and their chip and block numbers in chips and blocks (up to max). */
unsigned ngp_save_blocks(const ngp *m, uint8_t *chips, uint8_t *blocks, unsigned max);
/** @brief Marks every block clean after the caller stored the image. */
void ngp_save_clean(ngp *m);

/** @brief The framebuffer of the last whole frame as 0x00RRGGBB, NGP_KGE_WIDTH by NGP_KGE_HEIGHT. */
void ngp_picture(const ngp *m, uint32_t *out);

#endif

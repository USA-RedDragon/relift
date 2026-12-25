/**
 * @file saturn.h
 * @brief The Sega Saturn machine for relift: the SH-2 address space with its
 * cache-through mirror, the memories behind it, SMPC, SCU (interrupts,
 * timers, DMA, DSP registers), the VDP2 screen timing, register storage for
 * VDP1, SCSP and the CD block, both SH-2s on one ordered rl_sched (two CPUs
 * of the same ISA, each with its own SH7604 from runtime/cpus/sh/sh7604) and
 * the high-level BIOS boot.
 *
 * Time: one scheduler tick is one SH-2 clock (26.8741 MHz in 320 mode,
 * 28.6364 MHz in 352 mode on NTSC). A VDP2 dot is four clocks in both modes,
 * so a line is 427 dots (320 mode) or 455 dots (352 mode) and a frame is 263
 * lines (NTSC) or 313 (PAL).
 *
 * The slave SH-2 is the second scheduler CPU: it waits, out of the order,
 * until SMPC SSHON and stops again at SSHOFF. The 68EC000 sound CPU is a
 * third scheduler CPU slot (RL_SATURN_SOUND) left empty until the multi-ISA
 * core lands; SNDON and SNDOFF reach it through rl_saturn_config.sound.
 *
 * Hardware sources: Sega SCU User's Manual ST-097-R5, SMPC User's Manual
 * ST-169-R1, VDP2 User's Manual ST-058-R2, System Library User's Guide
 * ST-162-R1 and the Hitachi SH7604 Hardware Manual. Fresh C from those
 * manuals; no emulator code is ported.
 */
#ifndef RELIFT_SATURN_H
#define RELIFT_SATURN_H

#include <relift/sched.h>
#include <relift/sh/abi.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief The scheduler CPU slots: the two SH-2s and the 68EC000 to come. */
#define RL_SATURN_MASTER 0u
#define RL_SATURN_SLAVE 1u
#define RL_SATURN_SOUND 2u
#define RL_SATURN_CPUS 3u

/** @brief SH-2 clocks in Hz per TV system and dot mode. */
#define RL_SATURN_HZ_NTSC_320 26874100u
#define RL_SATURN_HZ_NTSC_352 28636360u
#define RL_SATURN_HZ_PAL_320 26687500u
#define RL_SATURN_HZ_PAL_352 28437500u

/** @brief SH-2 clocks per VDP2 dot, dots per line per dot mode, lines per frame per TV system. */
#define RL_SATURN_CLOCKS_PER_DOT 4u
#define RL_SATURN_DOTS_320 427u
#define RL_SATURN_DOTS_352 455u
#define RL_SATURN_LINES_NTSC 263u
#define RL_SATURN_LINES_PAL 313u

/** @brief Scheduler lines the machine uses: each SH-2's interrupt request and the slave's power doorbell. */
#define RL_SATURN_LINE_MASTER 0u
#define RL_SATURN_LINE_SLAVE 1u
#define RL_SATURN_LINE_POWER 2u

/** @brief Memories of the address space, for rl_saturn_region. */
typedef enum rl_saturn_region_id {
    RL_SATURN_WRAM_L,
    RL_SATURN_WRAM_H,
    RL_SATURN_BACKUP,
    RL_SATURN_SOUND_RAM,
    RL_SATURN_VDP1_VRAM,
    RL_SATURN_VDP1_FB,
    RL_SATURN_VDP2_VRAM,
    RL_SATURN_VDP2_CRAM,
    RL_SATURN_REGIONS
} rl_saturn_region_id;

/** @brief Sizes of the memories. */
#define RL_SATURN_WRAM_SIZE 0x100000u
#define RL_SATURN_BACKUP_SIZE 0x8000u
#define RL_SATURN_SOUND_RAM_SIZE 0x80000u
#define RL_SATURN_VDP1_VRAM_SIZE 0x80000u
#define RL_SATURN_VDP1_FB_SIZE 0x40000u
#define RL_SATURN_VDP2_VRAM_SIZE 0x80000u
#define RL_SATURN_VDP2_CRAM_SIZE 0x1000u

/**
 * @brief Buttons of a standard pad as the input hook reports them: 1 = pressed, at the bit each has in the
 * pad's two data bytes (SMPC manual table 3.18), which the SMPC returns active low.
 */
#define RL_SATURN_PAD_RIGHT 0x8000u
#define RL_SATURN_PAD_LEFT 0x4000u
#define RL_SATURN_PAD_DOWN 0x2000u
#define RL_SATURN_PAD_UP 0x1000u
#define RL_SATURN_PAD_START 0x0800u
#define RL_SATURN_PAD_A 0x0400u
#define RL_SATURN_PAD_C 0x0200u
#define RL_SATURN_PAD_B 0x0100u
#define RL_SATURN_PAD_R 0x0080u
#define RL_SATURN_PAD_X 0x0040u
#define RL_SATURN_PAD_Y 0x0020u
#define RL_SATURN_PAD_Z 0x0010u
#define RL_SATURN_PAD_L 0x0008u
#define RL_SATURN_PAD_BUTTONS 0xFFF8u

/** @brief The 68EC000 hook: SNDON and SNDOFF at the tick the command completes. */
typedef struct rl_saturn_sound {
    void *opaque;
    void (*power)(void *opaque, bool on, uint64_t now);
} rl_saturn_sound;

/** @brief Machine settings for rl_saturn_create. Zero is a NTSC North America console with the host clock. */
typedef struct rl_saturn_config {
    /** @brief PAL timing (313 lines, PAL clocks and the TVSTAT PAL bit). */
    bool pal;
    /** @brief The SMPC area code (OREG9), 0 for North America (4). */
    uint8_t area;
    /** @brief A fixed RTC start for repeatable runs, in seconds since 1970-01-01 UTC; 0 uses rtc_now. */
    int64_t rtc_epoch;
    /** @brief The host clock in seconds since 1970-01-01 UTC, read once at power on; NULL reads time(). */
    int64_t (*rtc_now)(void *opaque);
    /** @brief The pads: buttons pressed on port (0 or 1), RL_SATURN_PAD_* bits. NULL reports nothing pressed. */
    uint16_t (*pad)(void *opaque, unsigned port);
    /** @brief Ports with a standard pad, bit 0 port 1, bit 1 port 2; 0 means both. */
    uint8_t pads;
    /** @brief Passed to rtc_now and pad. */
    void *opaque;
    /** @brief The sound CPU hook. */
    rl_saturn_sound sound;
    /** @brief SYSRES completed: the host restarts the machine. NULL ignores it. */
    void (*sysres)(void *opaque);
} rl_saturn_config;

/** @brief The machine; opaque outside the guest layer. */
typedef struct rl_saturn rl_saturn;

/** @brief A powered-on machine with cleared memories, or NULL. cfg may be NULL. */
rl_saturn *rl_saturn_create(const rl_saturn_config *cfg);
/** @brief Frees the machine; its scheduler stays the caller's. */
void rl_saturn_destroy(rl_saturn *m);

/**
 * @brief Puts the machine on s: master and slave are two CPUs of s added with ratio 1 (one tick per SH-2 clock),
 * s should be ordered (rl_sched_config.ordered). Registers the devices and both SH7604s, maps the device ranges at
 * their physical and cache-through addresses and starts the screen timing. Returns 0 or -1.
 */
int rl_saturn_attach(rl_saturn *m, rl_sched *s, rl_sched_cpu *master, rl_sched_cpu *slave);
/** @brief The scheduler CPU of slot cpu, NULL for the empty sound slot. */
rl_sched_cpu *rl_saturn_cpu(const rl_saturn *m, unsigned cpu);
/** @brief The SH7604 of cpu (master or slave). */
struct rl_sh7604 *rl_saturn_sh7604(rl_saturn *m, unsigned cpu);

/**
 * @brief Binds the SH layer's thread t to cpu (master or slave): rl_sh7604_bind, the machine's acknowledge (the
 * SCU's vector and request drop on the master, the slave's blanking requests on the slave) and rl_sh_attach. For the
 * slave it also installs the power hook that parks it at SSHOFF and restarts it at SSHON. mem is the lifted code's
 * memory base. Returns 0 or -1.
 */
int rl_saturn_bind(rl_saturn *m, unsigned cpu, struct rl_thread *t, uint8_t *mem);
/**
 * @brief Gives the slave its fiber: it waits for SSHON, then runs from the slave entry (rl_saturn_slave_entry) and
 * leaves when its code returns or when nothing can wake it. Turns on ordering of shared accesses. Returns 0 or -1.
 */
int rl_saturn_spawn_slave(rl_saturn *m);
/** @brief Ends the timed device work (screen timing, SMPC commands) so a run can wind down. */
void rl_saturn_stop(rl_saturn *m);

/**
 * @brief A read by cpu of size bytes (1, 2 or 4) at SH-2 address addr at the CPU's tick: orders it against the
 * other CPU when shared, decodes the cache-through mirror and the access width rules of the region.
 */
uint32_t rl_saturn_read(rl_saturn *m, unsigned cpu, uint32_t addr, uint32_t size);
/** @brief The write twin of rl_saturn_read. */
void rl_saturn_write(rl_saturn *m, unsigned cpu, uint32_t addr, uint32_t size, uint32_t value);
/** @brief An untimed read of memory (no device, no order): for loaders, HLE and tests. Unmapped reads 0. */
uint32_t rl_saturn_load(const rl_saturn *m, uint32_t addr, uint32_t size);
/** @brief The write twin of rl_saturn_load; device addresses are dropped. */
void rl_saturn_store(rl_saturn *m, uint32_t addr, uint32_t size, uint32_t value);
/** @brief The bytes of a memory region. */
uint8_t *rl_saturn_region(rl_saturn *m, rl_saturn_region_id r);

/** @brief Whether the slave runs (SSHON done, no SSHOFF since). */
bool rl_saturn_slave_on(const rl_saturn *m);
/** @brief The SH-2 clock in Hz for the current dot mode. */
uint32_t rl_saturn_hz(const rl_saturn *m);
/** @brief The VDP2 line and dot at the current time of cpu. */
void rl_saturn_beam(rl_saturn *m, unsigned cpu, uint32_t *line, uint32_t *dot);

/** @brief The inputs of the HLE boot, as the disc importer hands them over. */
typedef struct rl_saturn_image {
    /** @brief IP.BIN: the system area's first ip_size bytes (header at 0, ip_size at 0xE0). */
    const uint8_t *ip;
    size_t ip_size;
    /** @brief The 1st read file's bytes, loaded at the IP.BIN 1st read address (0xF0). */
    const uint8_t *first_read;
    size_t first_read_size;
} rl_saturn_image;

/** @brief Where the BIOS loads IP.BIN and where the HLE boot starts the master. */
#define RL_SATURN_IP_ADDRESS 0x06002000u
#define RL_SATURN_AIP_OFFSET 0xE00u
/** @brief Default stacks when IP.BIN gives 0. */
#define RL_SATURN_STACK_MASTER 0x06002000u
#define RL_SATURN_STACK_SLAVE 0x06001000u
/** @brief The vector tables the BIOS leaves: master VBR and slave VBR. */
#define RL_SATURN_VBR_MASTER 0x06000000u
#define RL_SATURN_VBR_SLAVE 0x06000400u

/**
 * @brief The HLE boot: the post-BIOS state (vector tables, the BIOS function table at 0x06000200 filled with the
 * HLE stub addresses, SCU mask, SH7604 interrupt setup, VBR, SR and stacks), IP.BIN at RL_SATURN_IP_ADDRESS and the
 * 1st read file at its address. Returns the master's entry: the area code group (IP + 0xE00), whose entries branch
 * over their text into the application initial program; the security code is not run. Returns 0 when the image is
 * unusable (no IP, a 1st read outside work RAM).
 */
uint32_t rl_saturn_boot(rl_saturn *m, const rl_saturn_image *img);
/** @brief The slave's start after SSHON: resets its registers as the BIOS does and returns the PC (the vector at 0x06000250). */
uint32_t rl_saturn_slave_entry(rl_saturn *m, rl_ctx *c);

/** @brief The first and last HLE BIOS stub address: lifted calls through the function table land on these. */
#define RL_SATURN_BIOS_STUBS 0x00000600u
#define RL_SATURN_BIOS_STUBS_END 0x00000700u
/** @brief The HLE BIOS's lifted-function entries (one per stub) for the program's unit, and their count. */
const rl_fn_entry *rl_saturn_bios_fns(size_t *count);

#endif

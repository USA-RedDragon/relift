/**
 * @file gc.h
 * @brief The GameCube machine, over the core only: MEM1 and its cached and
 * uncached windows, the device register pages, EXI (three channels, with
 * the IPL chip's debug UART on channel 0, device 1) and the high-level boot
 * of a DOL (what the IPL leaves, with no Nintendo code run).
 *
 * The machine knows no CPU: the run layer passes the CPU's device accesses
 * to rl_gc_read and rl_gc_write, and lifted code reaches MEM1 directly
 * through rl_gc_mem1 at the addresses rl_gc_is_mem1 accepts.
 *
 * Register layouts from YAGCD (documentation, facts); the UART protocol as
 * libogc 3.2.1's WriteUARTN drives it (zlib license).
 */
#ifndef RELIFT_GC_H
#define RELIFT_GC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief Bytes of MEM1. */
#define RL_GC_MEM1_SIZE 0x1800000u
/** @brief The cached window of MEM1. */
#define RL_GC_MEM1_CACHED 0x80000000u
/** @brief The uncached window of MEM1. */
#define RL_GC_MEM1_UNCACHED 0xC0000000u
/** @brief Bus clock (Hz), at 0x800000F8. */
#define RL_GC_BUS_HZ 162000000u
/** @brief CPU clock (Hz), at 0x800000FC. */
#define RL_GC_CPU_HZ 486000000u
/** @brief The first EXI register (channel 0 CSR). */
#define RL_GC_EXI_BASE 0xCC006800u
/** @brief The IPL chip's address of the debug UART, as its command word holds it. */
#define RL_GC_UART_ADDR 0x20010000u

/** @brief Bytes of the locked cache: half the L1 data cache, a scratchpad when HID2[LCE] is set. */
#define RL_GC_LC_SIZE 0x4000u
/** @brief Where the SDKs map the locked cache (DBAT3): its own store, not MEM1. */
#define RL_GC_LC_BASE 0xE0000000u

/** @brief The processor interface's interrupt cause register (YAGCD 5.4). */
#define RL_GC_PI_INTSR 0xCC003000u
/** @brief Its mask register: the CPU's external line is INTSR & INTMR != 0. */
#define RL_GC_PI_INTMR 0xCC003004u
/**
 * @brief The mail the DSP's boot ROM sends after a reset: the value the
 * SDK's __DSP_boot_task checks (matching decompilation zeldaret/tww,
 * libs/dolphin/src/dsp/dsp_task.c). The ROM is console firmware and is
 * modelled only by this observable effect.
 */
#define RL_GC_DSP_BOOT_MAIL 0x8071FEEDu
/** @brief Time base ticks from a DSP reset to its boot mail (inferred: no public timing; 100 us). */
#define RL_GC_DSP_BOOT_DELAY 4050u
/** @brief VI register DI0's high half (DI1 to DI3 follow every 4 bytes): bit 15 the status, bit 12 the enable, bits 10-0
 * VCT, the line (from 1) in the frame; the low half's bits 10-0 HCT, the position in the line (Dolphin VideoInterface.h
 * UVIInterruptRegister). */
#define RL_GC_VI_DI0 0xCC002030u
/** @brief VI HTR0's low half: bits 9-0 HLW, the half line's width in samples (429 for NTSC). */
#define RL_GC_VI_HTR0_LO 0xCC002006u
/** @brief Time base ticks per second: the bus clock over 4. */
#define RL_GC_TB_HZ 40500000u
/** @brief The IPL chip's real-time clock register address (YAGCD 5.2.1; the command's low byte is ignored). */
#define RL_GC_IPL_RTC 0x20000000u
/** @brief Time base ticks per half line: HLW (429) samples of the 13.5 MHz sample clock, 40.5 MHz / 31,468.5 Hz. */
#define RL_GC_VI_HALF_LINE 1287u
/** @brief Half lines per NTSC frame (two fields of 262.5 lines); a display interrupt fires once a frame. */
#define RL_GC_VI_FRAME_HALF_LINES 1050u
/** @brief Time base ticks per NTSC field: 525 half lines, 40.5 MHz / 59.94 Hz. */
#define RL_GC_VI_FIELD 675675u
/** @brief PI INTSR's command processor source. */
#define RL_GC_PI_CP (1u << 11)
/** @brief PI INTSR's VI source. */
#define RL_GC_PI_VI (1u << 8)
/** @brief PI INTSR bit 16, RSWST (YAGCD 5.6): the reset switch's state, 1 while released (libogc reads 0 as pressed). */
#define RL_GC_PI_RSWST (1u << 16)

/** @brief The write-gather pipe (YAGCD 5.2): every CPU store to its first 32 bytes is a byte of the GPU's command stream. */
#define RL_GC_GATHER_PIPE 0xCC008000u
/** @brief The PI FIFO's base, end (the last 32-byte block's address) and write pointer (YAGCD 5.6). */
#define RL_GC_PI_FIFO_BASE 0xCC00300Cu
#define RL_GC_PI_FIFO_END 0xCC003010u
#define RL_GC_PI_FIFO_WP 0xCC003014u
/** @brief CP_CR's low byte (CP register 0x02) and its bit 4: the PI FIFO is the GPU's FIFO (the CPU writes what the GPU reads). */
#define RL_GC_CP_CR_LO 0xCC000003u
#define RL_GC_CP_CR_LINK 0x10u
/** @brief PE_CTRL (YAGCD 5.4): bits 0, 1 enable token and finish interrupts; bits 2, 3 acknowledge them (write only). */
#define RL_GC_PE_CTRL 0xCC00100Au
/** @brief The last token reached by the pixel engine (read only). */
#define RL_GC_PE_TOKEN 0xCC00100Eu
/** @brief Six pixel metrics, low halfword first, four bytes apart. */
#define RL_GC_PE_PERF 0xCC001018u
/** @brief PI INTSR's pixel engine sources: bit 9 a token, bit 10 a finish. */
#define RL_GC_PI_PE_TOKEN (1u << 9)
#define RL_GC_PI_PE_FINISH (1u << 10)

/** @brief The machine; opaque. */
typedef struct rl_gc rl_gc;

typedef enum rl_gc_model { RL_GC_GAMECUBE, RL_GC_WII } rl_gc_model;
#define RL_GC_MEM2_SIZE 0x4000000u
#define RL_GC_MEM2_CACHED 0x90000000u
#define RL_GC_MEM2_PHYS 0x10000000u
#define RL_WII_CPU_HZ 729000000u
#define RL_WII_BUS_HZ 243000000u
#define RL_GC_PI_IPC (1u << 14)

rl_gc *rl_gc_create_model(rl_gc_model model);
rl_gc *rl_gc_create_model_on(rl_gc_model model, uint8_t *mem1, uint8_t *mem2);

/** @brief Why rl_gc_boot_dol refused a file. */
typedef enum rl_gc_boot_err {
    RL_GC_BOOT_OK = 0,
    /** @brief Shorter than the 0x100-byte header. */
    RL_GC_BOOT_SHORT,
    /** @brief A section's bytes lie outside the file or in the header. */
    RL_GC_BOOT_SECTION_OUTSIDE_FILE,
    /** @brief A section or the BSS lies outside MEM1's windows. */
    RL_GC_BOOT_OUTSIDE_MEM1,
    /** @brief No text section holds the entry. */
    RL_GC_BOOT_ENTRY,
} rl_gc_boot_err;

/** @brief Sets the IPL real-time clock to Unix time unix_s (it counts from 2000-01-01; the default is RELIFT_GC_RTC, else the host clock). */
void rl_gc_set_rtc(rl_gc *m, uint64_t unix_s);
/** @brief Sets the time the devices see, in time base ticks of the CPU clock (the guest's time base writes do not move
 * it: the video's beam does not follow them); the run layer calls it before each device access. */
void rl_gc_set_now(rl_gc *m, uint64_t tb);
void rl_gc_advance(rl_gc *m, uint64_t tb);
/** @brief Next disc command completion, or UINT64_MAX when idle. */
uint64_t rl_gc_di_next(const rl_gc *m);
/** @brief Attach a plain, read-only GameCube disc image. */
bool rl_gc_mount_disc(rl_gc *m, const char *path);

/** @brief Insert a writable raw memory card in slot A; create a blank 4 Mbit card if absent. */
bool rl_gc_mount_card(rl_gc *m, const char *path);
/**
 * @brief Mount the per-game card <dir>/<six-character disc ID>.card.raw in slot A, creating the folder and a blank
 * (erased) card on first use, as Dolphin does for a new game. Needs the disc mounted first; false without one.
 */
bool rl_gc_mount_default_card(rl_gc *m, const char *dir);
/** @brief Read a byte range from the mounted disc, without issuing guest DI commands. */
bool rl_gc_disc_read(rl_gc *m, uint64_t offset, void *dest, uint32_t size);
/** @brief VI field number counts blank fields too. Height is per field, stride in bytes; odd is zero for progressive. */
typedef void rl_gc_scanout_fn(void *user, uint64_t field, uint32_t addr, uint32_t odd, uint32_t width, uint32_t height, uint32_t stride);
void rl_gc_set_scanout(rl_gc *m, rl_gc_scanout_fn *fn, void *user);
/** @brief The time base at which the next display interrupt not raised yet asserts; UINT64_MAX when none is enabled. */
uint64_t rl_gc_vi_next(const rl_gc *m);
/** @brief On a Wii, the time base tick at which IOS's next reply is due (rl_gc_ipc_bind_next), else UINT64_MAX. */
uint64_t rl_gc_hw_next(const rl_gc *m);
/** @brief Names the function that gives IOS's next reply time to wait for in the idle loop (NULL: none). */
void rl_gc_ipc_bind_next(rl_gc *m, void *user, uint64_t (*next)(void *));
/** @brief Whether a Wii runs the VI at 54 MHz (480p). Always false on a GameCube. */
bool rl_gc_progressive(const rl_gc *m);
/** @brief The Wii's 16:9 setting (the console's widescreen, from the host settings). The guest draws the same
 * 640 pixel width; a host scales the frame to this aspect. Ignored, and false, on a GameCube. */
void rl_gc_set_widescreen(rl_gc *m, bool wide);
bool rl_gc_widescreen(const rl_gc *m);
/** @brief Whether the CPU's external interrupt line is raised (PI INTSR & INTMR). */
bool rl_gc_external(const rl_gc *m);

/** @brief A new machine with MEM1 zeroed; NULL when memory is short. */
rl_gc *rl_gc_create(void);
/**
 * @brief A new machine over the caller's MEM1 (RL_GC_MEM1_SIZE bytes, such
 * as the guest window's cached view, where lifted code reaches it), which
 * the machine neither zeroes nor frees; NULL when memory is short.
 */
rl_gc *rl_gc_create_on(uint8_t *mem1);
/** @brief Frees the machine. */
void rl_gc_destroy(rl_gc *m);

/** @brief MEM1, physical address 0 upward (RL_GC_MEM1_SIZE bytes, guest byte order). */
uint8_t *rl_gc_mem1(rl_gc *m);

/**
 * @brief The physical offset in MEM1 of address a when all n bytes from it
 * are in MEM1's cached or uncached window, or its physical window at 0
 * (where code running with translation off reaches it); -1 otherwise.
 */
int64_t rl_gc_mem1_offset(uint32_t a, uint32_t n);

/** @brief Whether n bytes at virtual address a are plain MEM1. */
static inline bool rl_gc_is_mem1(uint32_t a, uint32_t n) { return rl_gc_mem1_offset(a, n) >= 0; }

/**
 * @brief Lays the DOL file into MEM1 as the IPL leaves it: the sections at
 * their addresses, the BSS zeroed, the low-memory globals programs read
 * (boot magic 0x0D15EA5E, memory size, console type, arena top, the bus
 * and CPU clocks). Gives the entry in *entry.
 */
rl_gc_boot_err rl_gc_boot_dol(rl_gc *m, const uint8_t *dol, size_t len, uint32_t *entry);

/**
 * @brief A CPU read of n (1, 2 or 4) bytes at virtual address a outside
 * plain MEM1: a device register, or 0 for an unmapped address (counted in
 * rl_gc_unmapped). The value is the register's, in host order.
 */
uint32_t rl_gc_read(rl_gc *m, uint32_t a, unsigned n);
/** @brief A CPU write of n (1, 2 or 4) bytes of v at virtual address a outside plain MEM1. */
void rl_gc_write(rl_gc *m, uint32_t a, unsigned n, uint32_t v);
/** @brief Write 1, 2 or 4 bytes to the gather pipe in memory order (first byte low). */
void rl_gc_gather(rl_gc *m, unsigned n, uint32_t value);

/** @brief Next device wakeup in time-base ticks, or UINT64_MAX when idle. */
uint64_t rl_gc_audio_next(const rl_gc *m);

/** @brief The locked cache's 16 KiB (guest byte order). */
uint8_t *rl_gc_lc(rl_gc *m);

/**
 * @brief The locked-cache DMA of a DMAL write with DMA_T set: dmau and dmal
 * as the CPU holds them (750CL manual: MEM_ADDR and DMA_LEN_U in DMAU,
 * LC_ADDR, DMA_LD, DMA_LEN_L and DMA_T in DMAL; a length of 0 lines is 128).
 * Copies 32-byte lines between MEM1 and the locked cache, done at once.
 * Returns 0, or -1 when the memory address is outside MEM1 (nothing copied).
 */
int rl_gc_lc_dma(rl_gc *m, uint32_t dmau, uint32_t dmal);

/** @brief Accesses to addresses no device answers, since creation. */
uint64_t rl_gc_unmapped(const rl_gc *m);

/**
 * @brief Where the debug UART's bytes go: called once per byte written,
 * in order. NULL (the default) keeps them only in the machine's buffer.
 */
typedef void rl_gc_uart_fn(void *user, uint8_t byte);
/** @brief Sets the UART sink. */
void rl_gc_set_uart(rl_gc *m, rl_gc_uart_fn *fn, void *user);
/** @brief One CPU EFB word transaction, with the PE's five direct-access registers (not the BP draw state). */
typedef struct rl_gc_efb {
    uint32_t x, y, value;
    bool depth, write;
    uint16_t zmode, blend, dst_alpha, alpha_test, alpha_read;
} rl_gc_efb;
/** @brief Returns a guest ARGB or depth word for a peek. The return value of a poke is ignored. */
typedef uint32_t rl_gc_efb_fn(void *user, const rl_gc_efb *access);
/** @brief Installs the EFB handler. Without one, peeks return zero and pokes are dropped. */
void rl_gc_set_efb(rl_gc *m, rl_gc_efb_fn *fn, void *user);
/** @brief Where the GPU's command stream goes: called in order with each burst the GP reads, or each store before FIFO setup. */
typedef void rl_gc_gx_fn(void *user, const uint8_t *bytes, size_t n);
/** @brief Sets the command stream's sink (NULL, the default, drops the bytes). */
void rl_gc_set_gx(rl_gc *m, rl_gc_gx_fn *fn, void *user);
/** @brief Latches the token (BP 0x47/0x48); only 0x48 requests the interrupt on PI bit 9. */
void rl_gc_pe_token(rl_gc *m, uint16_t value, bool interrupt);
/** @brief Read-only PE halfwords, by byte offset in the PE register block. */
typedef uint16_t rl_gc_pe_feedback_fn(void *user, uint32_t offset);
void rl_gc_set_pe_feedback(rl_gc *m, rl_gc_pe_feedback_fn *fn, void *user);
/** @brief PE_DONE requests the finish interrupt on PI bit 10 while its enable is set. */
void rl_gc_pe_finish(rl_gc *m);

/** @brief The bytes the UART received so far, and their count in *len. */
const uint8_t *rl_gc_uart_bytes(const rl_gc *m, size_t *len);

#endif
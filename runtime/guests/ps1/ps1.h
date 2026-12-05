/**
 * @file ps1.h
 * @brief The PlayStation machine's physical memory map over the core only:
 * main RAM (2 MiB, mirrored four times in the first 8 MiB), the expansion
 * region 1, the scratchpad (1 KiB), the I/O window with the memory control
 * registers, expansion region 2, the BIOS ROM (512 KiB) and the cache
 * control register at 0xFFFE0130, and the segment translation of the
 * R3000A's virtual addresses (KUSEG, KSEG0, KSEG1 and KSEG2, with the
 * user-mode address check).
 *
 * The machine knows no CPU. The run layer asks rl_ps1_translate for a
 * physical address and passes the access to rl_ps1_read or rl_ps1_write,
 * and lifted code reaches RAM directly through rl_ps1_ram. Devices plug
 * into the I/O window through rl_ps1_set_io. Memory is little-endian.
 *
 * The GPU's command side (gpu.c: GP0 gathering, GP1, GPUSTAT; drawing
 * is a renderer's), the DMA controller (dma.c, transfers not timed yet), the root counters (timers.c, system clock sources only: the dot clock
 * and hblank sources and the timer 0 and 1 sync modes need the GPU) and
 * the interrupt controller (I_STAT and I_MASK) are the machine's too: its
 * output drives the CPU's IP2 through a scheduler line (rl_ps1_attach).
 *
 * Facts: psx-spx "Memory Map", "Memory Control", "Cache Control" and
 * "Interrupts", "Timers",
 * "DMA Channels" and "GPU".
 */
#ifndef RELIFT_PS1_H
#define RELIFT_PS1_H

#include <relift/abi_core.h>
#include <relift/sched.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief Bytes of main RAM. */
#define RL_PS1_RAM_SIZE 0x200000u
/** @brief Bytes of the RAM window: RAM repeats every RL_PS1_RAM_SIZE bytes inside it. */
#define RL_PS1_RAM_WINDOW 0x800000u
/** @brief Bytes of the scratchpad. */
#define RL_PS1_SCRATCH_SIZE 0x400u
/** @brief Bytes of the BIOS ROM. */
#define RL_PS1_BIOS_SIZE 0x80000u

/** @brief The physical addresses of the map. */
enum {
    RL_PS1_EXP1_BASE = 0x1F000000u,
    RL_PS1_EXP1_END = 0x1F800000u,
    RL_PS1_SCRATCH_BASE = 0x1F800000u,
    RL_PS1_IO_BASE = 0x1F801000u,
    RL_PS1_IO_END = 0x1F802000u,
    RL_PS1_EXP2_BASE = 0x1F802000u,
    RL_PS1_EXP2_END = 0x1F804000u,
    RL_PS1_BIOS_BASE = 0x1FC00000u,
    RL_PS1_BIOS_END = 0x1FC80000u,
    /** @brief Where the cache control register is, in KSEG2. */
    RL_PS1_CACHE_CTRL = 0xFFFE0130u,
    /** @brief The memory control registers at the start of the I/O window (base addresses and delays). */
    RL_PS1_MC1_FIRST = 0x1F801000u,
    RL_PS1_MC1_LAST = 0x1F801023u,
    /** @brief RAM_SIZE, memory control 2. */
    RL_PS1_RAM_SIZE_REG = 0x1F801060u,
    /** @brief I_STAT, the interrupt controller's pending bits. */
    RL_PS1_I_STAT = 0x1F801070u,
    /** @brief I_MASK, the interrupt controller's enable bits. */
    RL_PS1_I_MASK = 0x1F801074u,
    /** @brief Channel n's MADR, BCR and CHCR are at this plus 0x10 * n; DPCR at plus 0x70, DICR at plus 0x74. */
    RL_PS1_DMA_BASE = 0x1F801080u,
    /** @brief GP0 (write) and GPUREAD (read). */
    RL_PS1_GP0 = 0x1F801810u,
    /** @brief GP1 (write) and GPUSTAT (read). */
    RL_PS1_GP1 = 0x1F801814u,
    /** @brief Timer n's counter, mode and target are at this plus 0x10 * n, plus 0, 4 and 8. */
    RL_PS1_TIMER_BASE = 0x1F801100u,
};

/** @brief The interrupt sources, as bits of I_STAT and I_MASK (psx-spx "Interrupts"). */
enum {
    RL_PS1_IRQ_VBLANK = 1u << 0,
    RL_PS1_IRQ_GPU = 1u << 1,
    RL_PS1_IRQ_CDROM = 1u << 2,
    RL_PS1_IRQ_DMA = 1u << 3,
    RL_PS1_IRQ_TMR0 = 1u << 4,
    RL_PS1_IRQ_TMR1 = 1u << 5,
    RL_PS1_IRQ_TMR2 = 1u << 6,
    RL_PS1_IRQ_PAD = 1u << 7,
    RL_PS1_IRQ_SIO = 1u << 8,
    RL_PS1_IRQ_SPU = 1u << 9,
    RL_PS1_IRQ_LIGHTPEN = 1u << 10,
    /** @brief Every source; the other bits of I_STAT and I_MASK read 0 here. */
    RL_PS1_IRQ_ALL = 0x7FFu,
};

/** @brief The scheduler line of the interrupt controller's output, which is the CPU's IP2. */
#define RL_PS1_LINE_IRQ 2u

/** @brief The outcome of a translation. */
typedef enum rl_ps1_xlat {
    /** @brief Translated: the physical address is set. */
    RL_PS1_XLAT_OK,
    /** @brief User mode used an address of KSEG0, KSEG1 or KSEG2: address error. */
    RL_PS1_XLAT_ADDRESS,
    /** @brief No device answers there: bus error. */
    RL_PS1_XLAT_BUS,
} rl_ps1_xlat;

/**
 * @brief Translates a virtual address. user is Status.KUc: in user mode only
 * KUSEG is allowed. KUSEG, KSEG0 and KSEG1 reach the same physical space
 * (the top three bits are dropped for KSEG0 and KSEG1, which the scratchpad
 * does not answer in KSEG1); in KSEG2 only RL_PS1_CACHE_CTRL exists and it
 * is returned unchanged. A physical address no region answers (at or above
 * 0x20000000, or a hole of the map) is a bus error.
 */
RL_RUNTIME_API rl_ps1_xlat rl_ps1_translate(uint32_t vaddr, bool user, uint32_t *paddr);

/** @brief The machine; opaque. */
typedef struct rl_ps1 rl_ps1;

/** @brief A machine with zeroed RAM and scratchpad, the BIOS ROM empty (all bytes 0xFF), RAM_SIZE and the delay registers at their reset values, or NULL. */
RL_RUNTIME_API rl_ps1 *rl_ps1_create(void);
/** @brief Frees the machine. */
RL_RUNTIME_API void rl_ps1_destroy(rl_ps1 *m);
/** @brief RAM, RL_PS1_RAM_SIZE bytes: the base lifted code addresses physical memory from for 0 up to the size. */
RL_RUNTIME_API uint8_t *rl_ps1_ram(rl_ps1 *m);
/** @brief The scratchpad, RL_PS1_SCRATCH_SIZE bytes. */
RL_RUNTIME_API uint8_t *rl_ps1_scratch(rl_ps1 *m);
/** @brief Copies up to RL_PS1_BIOS_SIZE bytes into the BIOS ROM (the rest stays 0xFF). The caller supplies them; relift ships none. */
RL_RUNTIME_API void rl_ps1_set_bios(rl_ps1 *m, const uint8_t *bytes, size_t len);

/**
 * @brief The devices of the I/O window and of expansion region 2: one pair
 * of hooks for the addresses of RL_PS1_IO_BASE up to RL_PS1_EXP2_END that
 * the machine does not answer itself (the memory control registers and
 * RAM_SIZE are the machine's).
 * read gives the value of size 1, 2 or 4 bytes at paddr, write takes it.
 * Without hooks a read gives 0 and a write is dropped.
 */
typedef struct rl_ps1_io {
    uint32_t (*read)(void *user, uint32_t paddr, uint32_t size);
    void (*write)(void *user, uint32_t paddr, uint32_t size, uint32_t value);
    void *user;
} rl_ps1_io;
/** @brief Installs the I/O hooks. */
RL_RUNTIME_API void rl_ps1_set_io(rl_ps1 *m, const rl_ps1_io *io);

/**
 * @brief Status.IsC, the isolate cache bit: while set, loads and stores of
 * the CPU go to the data cache and not to the bus, and the machine drops
 * stores to RAM, scratchpad and the I/O window (the BIOS cache flush
 * relies on it); a load reads 0.
 */
RL_RUNTIME_API void rl_ps1_set_isolated(rl_ps1 *m, bool isolated);

/**
 * @brief A CPU load of size 1, 2 or 4 bytes at physical address paddr (or
 * RL_PS1_CACHE_CTRL). Returns false for a bus error. The value is
 * zero-extended; the caller sign-extends.
 */
RL_RUNTIME_API bool rl_ps1_read(rl_ps1 *m, uint32_t paddr, uint32_t size, uint32_t *value);
/** @brief A CPU store of size 1, 2 or 4 bytes. Returns false for a bus error. */
RL_RUNTIME_API bool rl_ps1_write(rl_ps1 *m, uint32_t paddr, uint32_t size, uint32_t value);

/**
 * @brief The cycles a CPU load of size bytes at paddr takes, the
 * instruction included, with the memory control registers as the BIOS sets
 * them: the nearest whole numbers of the ps1-tests cpu/access-time hardware
 * log (RAM 5, scratchpad 1, BIOS 7/13/25 for 8/16/32 bits, the I/O
 * registers 3, the CD-ROM 8/14/26, the SPU 18/18/39, the cache control
 * register 1/2/2, expansion 1 7/13/25, expansion 2 11/26/56). The log's
 * fractions come from DRAM refresh, which is not modeled; neither are
 * other delay register values, the write queue (stores cost nothing
 * extra) or instruction fetches.
 */
RL_RUNTIME_API uint32_t rl_ps1_access_cycles(uint32_t paddr, uint32_t size);

/** @brief The cache control register (0xFFFE0130). */
RL_RUNTIME_API uint32_t rl_ps1_cache_control(const rl_ps1 *m);

/**
 * @brief Attaches the machine to scheduler s and the CPU k it serves: the
 * interrupt controller's output drives line RL_PS1_LINE_IRQ, devices read
 * the cycle from k, and their interrupts are events of s. k may be NULL
 * (the cycle is then rl_ps1_set_now's).
 */
RL_RUNTIME_API void rl_ps1_attach(rl_ps1 *m, rl_sched *s, rl_sched_cpu *k);
/** @brief The cycle of a machine with no scheduler CPU (tests). */
RL_RUNTIME_API void rl_ps1_set_now(rl_ps1 *m, uint64_t now);
/** @brief Timer n's counter (0 to 2) at the current cycle. */
RL_RUNTIME_API uint32_t rl_ps1_timer_counter(rl_ps1 *m, uint32_t n);
/**
 * @brief A device raises interrupt bits (RL_PS1_IRQ_*): they are set in
 * I_STAT, which keeps them until the CPU acknowledges them by writing 0 to
 * them; writing 1 to an I_STAT bit changes nothing.
 */
RL_RUNTIME_API void rl_ps1_irq_raise(rl_ps1 *m, uint32_t bits);
/** @brief The controller's output: I_STAT & I_MASK nonzero. */
RL_RUNTIME_API bool rl_ps1_irq_line(const rl_ps1 *m);
/** @brief I_STAT. */
RL_RUNTIME_API uint32_t rl_ps1_irq_stat(const rl_ps1 *m);

/** @brief The device side of a DMA channel: a word to the device (from RAM) and a word from it (to RAM). */
typedef struct rl_ps1_dma_port {
    void (*write)(void *user, uint32_t word);
    uint32_t (*read)(void *user);
    void *user;
} rl_ps1_dma_port;
/** @brief Installs the device side of DMA channel ch (0 MDEC in, 1 MDEC out, 2 GPU, 3 CD-ROM, 4 SPU, 5 PIO); NULL removes it. Channel 6 (OTC) needs none. */
RL_RUNTIME_API void rl_ps1_set_dma_port(rl_ps1 *m, uint32_t ch, const rl_ps1_dma_port *port);

/** @brief The most words of one GP0 command the GPU gathers (a polyline is cut there). */
#define RL_PS1_GPU_CMD_MAX 256u

/** @brief The renderer behind the GPU's command side (all callbacks may be NULL). */
typedef struct rl_ps1_gpu_sink {
    /** @brief A whole GP0 command of n words (an upload's three header words). */
    void (*command)(void *user, const uint32_t *words, uint32_t n);
    /** @brief One data word of the current VRAM upload. */
    void (*data)(void *user, uint32_t word);
    /** @brief The next word of the current VRAM download. */
    uint32_t (*read)(void *user);
    /** @brief A GP1 display control word. */
    void (*display)(void *user, uint32_t word);
    void *user;
} rl_ps1_gpu_sink;
/** @brief Installs the renderer (NULL: commands are counted and dropped). */
RL_RUNTIME_API void rl_ps1_set_gpu_sink(rl_ps1 *m, const rl_ps1_gpu_sink *sink);
/** @brief A word written to GP0. */
RL_RUNTIME_API void rl_ps1_gp0(rl_ps1 *m, uint32_t word);
/** @brief A word written to GP1. */
RL_RUNTIME_API void rl_ps1_gp1(rl_ps1 *m, uint32_t word);
/** @brief GPUSTAT. */
RL_RUNTIME_API uint32_t rl_ps1_gpustat(const rl_ps1 *m);
/** @brief A read of GPUREAD. */
RL_RUNTIME_API uint32_t rl_ps1_gpuread(rl_ps1 *m);

/** @brief Counters for tests and --stats. */
typedef struct rl_ps1_stats {
    /** @brief Stores dropped by cache isolation. */
    uint64_t isolated_stores;
    /** @brief Stores to the BIOS ROM (dropped). */
    uint64_t rom_stores;
    /** @brief Reads and writes of the I/O window no hook was installed for. */
    uint64_t io_unhandled;
    /** @brief DMA transfers that could not start because their channel has no device port yet. */
    uint64_t dma_no_device;
    /** @brief Cycles the CPU waited for DMA. */
    uint64_t dma_cycles;
    /** @brief Whole GP0 commands. */
    uint64_t gpu_commands;
} rl_ps1_stats;
/** @brief The counters. */
RL_RUNTIME_API const rl_ps1_stats *rl_ps1_get_stats(const rl_ps1 *m);

#endif

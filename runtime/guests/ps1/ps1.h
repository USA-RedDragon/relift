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
 * The SPU (spu.c, with its voices and mixer in spu_voice.c and reverb in
 * spu_reverb.c; the capture buffers and CD audio input not yet), the
 * CD-ROM controller (cdrom.c, with disc images from disc.c), the
 * GPU's command side (gpu.c: GP0 gathering, GP1, GPUSTAT; drawing
 * is a renderer's), the DMA controller (dma.c), and the root counters
 * (timers.c: T0/T1 sync modes 0–3 gate or reset on horizontal/vertical
 * display-range blanking, respectively). The interrupt controller
 * (I_STAT and I_MASK) drives IP2 through a scheduler line (rl_ps1_attach).
 *
 * Facts: psx-spx "Memory Map", "Memory Control", "Cache Control" and
 * "Interrupts", "Timers",
 * "DMA Channels", "GPU",
 * "CDROM Drive" and "Sound Processing Unit (SPU)". The SPU's bus is 16
 * bits: an 8-bit write to an odd address is dropped, one to an even
 * address writes the value's low halfword, and a 32-bit write is two
 * halfword writes.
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
    /** @brief The CD-ROM controller's four banked byte registers. */
    RL_PS1_CDROM = 0x1F801800u,
    /** @brief The SPU's registers, 0x1F801C00 to 0x1F801FFF. */
    RL_PS1_SPU_BASE = 0x1F801C00u,
    RL_PS1_SPU_END = 0x1F802000u,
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
RL_RUNTIME_API void rl_ps1_set_expansion_rom(rl_ps1 *m, const uint8_t *data, size_t size);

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
 * them (RAM 5, scratchpad 1, BIOS 7/13/25 for 8/16/32 bits, the I/O
 * registers 3, the CD-ROM 8/14/26, the SPU 18/18/39, the cache control
 * register 1/2/2, expansion 1 7/13/25, expansion 2 11/26/56).
 *
 * inferred: each value is the ps1-tests cpu/access-time hardware log's
 * measured average rounded to the nearest whole cycle; the log's fractions
 * are taken to come from DRAM refresh, which is not modeled. Neither are
 * other delay register values, the write queue (stores cost nothing extra)
 * or instruction fetches.
 */
RL_RUNTIME_API uint32_t rl_ps1_access_cycles(uint32_t paddr, uint32_t size);

/** @brief Charges a 32-bit instruction fetch at virtual address addr and updates the modeled instruction cache. */
RL_RUNTIME_API uint32_t rl_ps1_icache_fetch(rl_ps1 *m, uint32_t addr);
/** @brief Invalidates all instruction cache lines. */
RL_RUNTIME_API void rl_ps1_icache_flush(rl_ps1 *m);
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

/**
 * @brief The device side of a DMA channel: a word to the device (from RAM)
 * and a word from it (to RAM). ready, when set, is the device's DMA
 * request: a SyncMode 1 transfer moves a block only while it is true and
 * otherwise waits for the device to raise it again; without it every
 * block moves at once.
 */
typedef struct rl_ps1_dma_port {
    void (*write)(void *user, uint32_t word);
    uint32_t (*read)(void *user);
    void *user;
    bool (*ready)(void *user);
    /** @brief Optional: for a transfer to RAM, where the word just read goes, in words from the transfer's address (MDEC out re-orders macroblocks); NULL for none. */
    int32_t (*offset)(void *user);
} rl_ps1_dma_port;
/** @brief Installs the device side of DMA channel ch (0 MDEC in, 1 MDEC out, 2 GPU, 3 CD-ROM, 4 SPU, 5 PIO); NULL removes it. Channel 6 (OTC) needs none. */
RL_RUNTIME_API void rl_ps1_set_dma_port(rl_ps1 *m, uint32_t ch, const rl_ps1_dma_port *port);

/** @brief Vertical blanks since the machine was attached to a scheduler (vblank.c: IRQ0, 59.826 Hz). */
RL_RUNTIME_API uint64_t rl_ps1_vblanks(const rl_ps1 *m);
RL_RUNTIME_API uint64_t rl_ps1_vblank_cycle(const rl_ps1 *m);
/** @brief The current guest field/frame duration as exact fractional nanoseconds, independent of host pacing. */
RL_RUNTIME_API void rl_ps1_video_frame_period_ns(const rl_ps1 *m, uint64_t *numerator, uint32_t *denominator);
/** @brief Calls hook(user, count) at each vertical blank, from the scheduler; NULL removes it. */
RL_RUNTIME_API void rl_ps1_set_vblank_hook(rl_ps1 *m, void (*hook)(void *user, uint64_t count), void *user);

/** @brief Bytes of the SPU's sound RAM. */
#define RL_PS1_SPU_RAM 0x80000u
/** @brief Takes up to max stereo frames (left, right) of the SPU's 44100 Hz output, oldest first, after bringing it up to the current cycle; returns how many. With max 0 (out may be NULL) it only brings the SPU up to date, which sends the frames due to a sink set by rl_ps1_set_spu_sink. */
RL_RUNTIME_API uint32_t rl_ps1_spu_samples(rl_ps1 *m, int16_t *out, uint32_t max);
/** @brief Sends each 44100 Hz stereo frame of the SPU to sink as it is made, instead of the queue rl_ps1_spu_samples reads; NULL restores the queue. */
RL_RUNTIME_API void rl_ps1_set_spu_sink(rl_ps1 *m, void (*sink)(void *user, int16_t l, int16_t r), void *user);
/** @brief The SPU's sound RAM (tests and debuggers). */
RL_RUNTIME_API const uint8_t *rl_ps1_spu_ram(const rl_ps1 *m);

/** @brief Bytes of a raw CD sector. */
#define RL_PS1_SECTOR_SIZE 2352u
/** @brief The most tracks a disc has. */
#define RL_PS1_DISC_MAX_TRACKS 99u

/** @brief A disc image the user supplies; opaque. */
typedef struct rl_ps1_disc rl_ps1_disc;
/** @brief The kinds of track. */
enum { RL_PS1_TRACK_AUDIO, RL_PS1_TRACK_MODE1, RL_PS1_TRACK_MODE2 };
/** @brief One track: its type and positions (sectors from 00:00:00): its pregap start (INDEX 00), INDEX 01, and its end. */
typedef struct rl_ps1_track {
    uint8_t type;
    uint32_t index0;
    uint32_t index1;
    uint32_t end;
} rl_ps1_track;
/** @brief Opens a .cue sheet and the 2352-byte-sector .bin files it names (relative to the sheet). NULL with a reason in err on failure. */
RL_RUNTIME_API rl_ps1_disc *rl_ps1_disc_open_cue(const char *cue_path, char *err, size_t errlen);
/** @brief Opens a CUE, a single-track raw BIN, or a cooked 2048-byte/sector ISO. */
RL_RUNTIME_API rl_ps1_disc *rl_ps1_disc_open(const char *path, char *err, size_t errlen);
/** @brief Closes the image. */
RL_RUNTIME_API void rl_ps1_disc_close(rl_ps1_disc *d);
/** @brief The number of tracks. */
RL_RUNTIME_API uint32_t rl_ps1_disc_tracks(const rl_ps1_disc *d);
/** @brief The lead-out's position: the end of the last track. */
RL_RUNTIME_API uint32_t rl_ps1_disc_leadout(const rl_ps1_disc *d);
/** @brief Track n (1-based). */
RL_RUNTIME_API bool rl_ps1_disc_track(const rl_ps1_disc *d, uint32_t n, rl_ps1_track *out);
/** @brief The track holding position pos, 0 for the lead-out. */
RL_RUNTIME_API uint32_t rl_ps1_disc_track_at(const rl_ps1_disc *d, uint32_t pos);
/** @brief Reads the raw sector at pos (zeros where no file holds data). False past the lead-out. */
RL_RUNTIME_API bool rl_ps1_disc_read(rl_ps1_disc *d, uint32_t pos, uint8_t out[RL_PS1_SECTOR_SIZE]);
/**
 * @brief The region letter of the disc's SCEx string ('I', 'A' or 'E'), or 0
 * for an unlicensed disc.
 *
 * inferred: the SCEx string lives in the disc's wobble groove, which an
 * image does not keep; the letter is taken from the license text in sector
 * 4 (00:02:04), which ends in "Inc." (Japan), "America" or "Europe" (spaces
 * inside the words ignored).
 */
RL_RUNTIME_API char rl_ps1_disc_region(rl_ps1_disc *d);
/**
 * @brief Inserts disc (NULL: none) and resets the CD-ROM controller. The
 * caller keeps the disc open while it is inserted. A read or write of 2 or
 * 4 bytes at the controller's registers is that many byte accesses of the
 * same register, as the bus does with the BIOS's delay setting (psx-spx:
 * auto-increment is off for the CD-ROM, which DMA relies on).
 */
RL_RUNTIME_API void rl_ps1_set_disc(rl_ps1 *m, rl_ps1_disc *disc);
/** @brief Opens the lid: the motor stops, reading and playing end, GetStat shows the shell bit and commands that need a disc answer not ready until it is closed. */
RL_RUNTIME_API void rl_ps1_cd_open_shell(rl_ps1 *m);
/** @brief Closes the lid (on disc, or NULL for none): the motor spins up and GetStat shows the shell bit once more. Opens the lid first when it is closed. A swap is open_shell, then this. */
RL_RUNTIME_API void rl_ps1_cd_close_shell(rl_ps1 *m, rl_ps1_disc *disc);

/** @brief Calls trace for each MDEC word: kind 0 a command word taken, 1 a data word the CPU read, 2 a data word DMA1 read, with offset the words it is moved by in RAM (the re-ordering of colour macroblocks). */
RL_RUNTIME_API void rl_ps1_set_mdec_trace(rl_ps1 *m, void (*trace)(void *user, uint32_t kind, uint32_t word, int32_t offset), void *user);

/** @brief Bytes of a memory card image: 1024 sectors of 128. */
#define RL_PS1_CARD_SIZE 0x20000u
/** @brief Connects (or disconnects) a digital pad on port 0 or 1 with the buttons held, a set bit per pressed button in psx-spx's order (bit 0 Select ... bit 15 Square). */
RL_RUNTIME_API void rl_ps1_set_pad(rl_ps1 *m, uint32_t port, bool connected, uint16_t buttons);
RL_RUNTIME_API void rl_ps1_set_pad_sticks(rl_ps1 *m, uint32_t port, uint8_t rx, uint8_t ry, uint8_t lx, uint8_t ly);
RL_RUNTIME_API bool rl_ps1_pad_analog_button(rl_ps1 *m, uint32_t port);
RL_RUNTIME_API void rl_ps1_set_rumble_hook(rl_ps1 *m, void (*rumble)(void *, uint32_t, uint8_t, uint8_t), void *user);
RL_RUNTIME_API void rl_ps1_set_multitap(rl_ps1 *m, uint32_t port, bool present);
RL_RUNTIME_API void rl_ps1_set_tap_pad(rl_ps1 *m, uint32_t port, uint32_t slot, bool connected, uint16_t buttons);
RL_RUNTIME_API void rl_ps1_set_tap_sticks(rl_ps1 *m, uint32_t port, uint32_t slot, uint8_t rx, uint8_t ry, uint8_t lx, uint8_t ly);
RL_RUNTIME_API bool rl_ps1_tap_analog_button(rl_ps1 *m, uint32_t port, uint32_t slot);
RL_RUNTIME_API void rl_ps1_set_sio1_tx(rl_ps1 *m, void (*tx)(void *, uint8_t), void *user);
RL_RUNTIME_API void rl_ps1_sio1_rx(rl_ps1 *m, uint8_t byte);
/** @brief Reads the digital pad report used by the BIOS's vblank handler: status, ID and active-low button bytes. */
RL_RUNTIME_API bool rl_ps1_pad_data(const rl_ps1 *m, uint32_t port, uint8_t out[4]);
/** @brief Inserts the RL_PS1_CARD_SIZE-byte memory card image data (kept and written by the machine; NULL removes the card) in slot 0 or 1; its FLAG byte starts at 08h. */
RL_RUNTIME_API void rl_ps1_set_card(rl_ps1 *m, uint32_t slot, uint8_t *data);
RL_RUNTIME_API void rl_ps1_set_card_backed(rl_ps1 *m, uint32_t slot, uint8_t *data,
                                         bool (*can_write)(void *), void *user);
/** @brief View the inserted image after advancing SIO to the current cycle; NULL if empty. */
RL_RUNTIME_API const uint8_t *rl_ps1_card_image(rl_ps1 *m, uint32_t slot);
/** @brief Insertion/validation identity, or 0 when empty. Not a write counter. */
RL_RUNTIME_API uint64_t rl_ps1_card_insertion(const rl_ps1 *m, uint32_t slot);
RL_RUNTIME_API bool rl_ps1_card_change_pending(const rl_ps1 *m, uint32_t slot);
RL_RUNTIME_API bool rl_ps1_card_acknowledge_change(rl_ps1 *m, uint32_t slot);
/** @brief Write bytes to the inserted image, using the same write counter as SIO. */
RL_RUNTIME_API bool rl_ps1_card_write_bytes(rl_ps1 *m, uint32_t slot, uint32_t offset, const uint8_t *src, uint32_t size);
/** @brief Bypasses file operations and updates the raw-sector conflict stamp. */
RL_RUNTIME_API bool rl_ps1_card_write_sector(rl_ps1 *m, uint32_t slot, uint32_t sector, const uint8_t *src);
/** @brief Identity of the most recent raw directory write or raw data change. */
RL_RUNTIME_API uint64_t rl_ps1_card_raw_generation(const rl_ps1 *m, uint32_t slot);
/** @brief Whether a raw write touched the range after the given raw generation. */
RL_RUNTIME_API bool rl_ps1_card_raw_changed(const rl_ps1 *m, uint32_t slot, uint32_t sector, uint32_t count, uint64_t since);
/** @brief Format the inserted image and mark it for the usual card flush. */
RL_RUNTIME_API bool rl_ps1_card_format_inserted(rl_ps1 *m, uint32_t slot);
/** @brief Number of card image changes tracked for persistence in this slot. */
RL_RUNTIME_API uint64_t rl_ps1_card_writes(const rl_ps1 *m, uint32_t slot);
/** @brief Fills data (RL_PS1_CARD_SIZE bytes) with a freshly formatted card (psx-spx "Memory Card Data Format": header and write test frames "MC", 15 free directory frames, no broken sectors). */
RL_RUNTIME_API void rl_ps1_card_format(uint8_t *data);
/** @brief Calls trace for each SIO0 byte: the byte sent, the byte received and the cycles from the byte's start to the device's /ACK (0 without one). */
RL_RUNTIME_API void rl_ps1_set_sio_trace(rl_ps1 *m, void (*trace)(void *user, uint8_t out, uint8_t in, uint32_t ack), void *user);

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
/**
 * @brief The displayed picture as 8-bit RGB: the display area at GP1(05h)'s
 * start, as wide as GP1(08h)'s horizontal resolution (256, 320, 368, 512
 * or 640) and 240 lines (480 when interlaced at 480), 15-bit colors
 * widened by repeating their top bits, or 24-bit pixels with GP1(08h) bit
 * 4. Sets w and h; with rgb NULL only that. Returns false, with black, when
 * the display is off (GP1(03h)).
 *
 * GP1(06h) and GP1(07h) place and crop the picture within the nominal
 * output dimensions, leaving the surrounding border black.
 */
RL_RUNTIME_API bool rl_ps1_display(const rl_ps1 *m, uint8_t *rgb, uint32_t *w, uint32_t *h);
struct rl_window;
/** @brief Presents rl_ps1_display's picture on window w through the window layer (picture settings apply there). */
RL_RUNTIME_API bool rl_ps1_present(struct rl_window *w, const rl_ps1 *m);
/** @brief VRAM, 1024 x 512 halfwords (15-bit color and the mask bit), row by row. */
RL_RUNTIME_API const uint16_t *rl_ps1_vram(const rl_ps1 *m);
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

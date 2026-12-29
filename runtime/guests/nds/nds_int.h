/**
 * @file nds_int.h
 * @brief The machine record and the helpers the files of this layer share.
 */
#ifndef RELIFT_NDS_INT_H
#define RELIFT_NDS_INT_H

#include "gpu2d.h"
#include "gpu3d.h"
#include "nds.h"
#include "nds_dev.h"
#include "slot1.h"
#include <relift/teak/dispatch.h>

/** @brief A tick that never comes. */
#define NDS_NEVER UINT64_MAX

/** @brief Bytes of each CPU's I/O register file stub (0x04000000 to 0x04001FFF). */
#define NDS_REGS 0x2000u

/** @brief Ticks from a request that meets IME and IE to the CPU's IRQ input (the spike's value, not measured). */
#define NDS_IRQ_DELAY 2u
/** @brief Words of each IPC FIFO. */
#define NDS_FIFO_WORDS 16u
/** @brief Offset of IPCFIFORECV from the I/O base. */
#define NDS_FIFORECV 0x100000u

/** @brief Lines drawn per frame; VBlank starts at this line. */
#define NDS_VISIBLE 192u
/** @brief Ticks from the start of a line to the HBlank flag and interrupt (the oracle's 1,584 bus cycles). */
#define NDS_HBLANK_TICKS 3168u

/** @brief SCFG_EXT7 bit 8 (extended ARM7 interrupts), the IE2 and IF2 bits that exist, and the ARM9's IE bits that stick in DSi mode. */
#define NDS_EXT7_IRQ 0x100u
#define NDS_IE2_BITS 0x7FF7u
#define NDS_IE9_DSI 0xFFFFFF7Fu

/** @brief Bytes of the new shared WRAM: WRAM-A, WRAM-B and WRAM-C of 256 KiB each, one after the other. */
#define NDS_NWRAM_SIZE 0xC0000u

/** @brief Bytes of one watched line of code memory. */
#define NDS_LINE 32u
/** @brief First watch line of each code memory: main RAM, shared work RAM, ARM7 work RAM, ITCM. */
enum {
    NDS_WATCH_MAIN = 0,
    NDS_WATCH_SWRAM = NDS_WATCH_MAIN + RL_NDS_DSI_MAIN_SIZE / NDS_LINE,
    NDS_WATCH_WRAM7 = NDS_WATCH_SWRAM + RL_NDS_SWRAM_SIZE / NDS_LINE,
    NDS_WATCH_ITCM = NDS_WATCH_WRAM7 + RL_NDS_WRAM7_SIZE / NDS_LINE,
    NDS_WATCH_VRAM = NDS_WATCH_ITCM + RL_CP15_ITCM_SIZE / NDS_LINE,
    NDS_WATCH_NWRAM = NDS_WATCH_VRAM + RL_NDS_VRAM_SIZE / NDS_LINE,
    NDS_WATCH_LINES = NDS_WATCH_NWRAM + NDS_NWRAM_SIZE / NDS_LINE,
};

/** @brief The video RAM banks A to I. */
enum {
    NDS_BANK_A,
    NDS_BANK_B,
    NDS_BANK_C,
    NDS_BANK_D,
    NDS_BANK_E,
    NDS_BANK_F,
    NDS_BANK_G,
    NDS_BANK_H,
    NDS_BANK_I,
    NDS_BANKS
};

/** @brief The views of video RAM (vram.c): what the CPUs and the engines see. */
enum {
    /** @brief The ARM9's plain access, 0x06800000 mirrored every 1 MiB. */
    NDS_V_LCDC,
    /** @brief Engine A BG (512 KiB) and engine B BG (128 KiB), also the ARM9's 0x06000000 and 0x06200000. */
    NDS_V_BGA,
    NDS_V_BGB,
    /** @brief Engine A OBJ (256 KiB) and engine B OBJ (128 KiB), 0x06400000 and 0x06600000. */
    NDS_V_OBJA,
    NDS_V_OBJB,
    /** @brief The ARM7's 0x06000000 (C and D as work RAM, 256 KiB). */
    NDS_V_ARM7,
    /** @brief The four 128 KiB texture slots and the six 16 KiB texture palette slots of the 3D engine. */
    NDS_V_TEX,
    NDS_V_TEXPAL,
    /** @brief The extended palettes: BG (four 8 KiB slots) and OBJ (8 KiB) of each engine. */
    NDS_V_BGEXTA,
    NDS_V_OBJEXTA,
    NDS_V_BGEXTB,
    NDS_V_OBJEXTB,
    NDS_VIEWS
};
/** @brief Pages of all views together. */
#define NDS_VPAGES 194u

/** @brief One page of a view: the banks that answer it. */
typedef struct nds_vpage {
    /** @brief The page's first byte when exactly one bank answers it, else NULL. */
    uint8_t *p;
    /** @brief One bit per bank that answers the page. */
    uint16_t banks;
    /** @brief For each bank of banks, the offset in rl_nds.vram of the page's first byte. */
    uint32_t at[NDS_BANKS];
} nds_vpage;

/** @brief Where a view's pages sit in rl_nds.vpg. */
typedef struct nds_vview {
    /** @brief Index of its first page. */
    uint16_t first;
    /** @brief Page count minus one (a power of two minus one). */
    uint16_t pages;
    /** @brief log2 of the page size. */
    uint8_t shift;
    /** @brief The page size minus one. */
    uint32_t mask;
} nds_vview;

/** @brief The interrupt controller of one CPU. */
typedef struct nds_irq {
    uint32_t ie, iflag;
    /** @brief IE2 and IF2 (the ARM7 in DSi mode). */
    uint32_t ie2, if2;
    bool ime;
    /** @brief The tick from which the IRQ input is asserted, NDS_NEVER while IME, IE and IF do not meet. */
    uint64_t line_at;
    /** @brief The tick from which IE & IF wakes a halted CPU, NDS_NEVER while it is zero. */
    uint64_t wake_at;
} nds_irq;

/** @brief One IPC FIFO (the send FIFO of one CPU). */
typedef struct nds_fifo {
    uint32_t q[NDS_FIFO_WORDS];
    uint8_t rd, n;
} nds_fifo;

/** @brief IPCSYNC and the FIFOs. */
typedef struct nds_ipc {
    /** @brief IPCSYNC bits 8 to 11 and 14 written by each CPU. */
    uint8_t sync_out[2];
    bool sync_irq[2];
    /** @brief IPCFIFOCNT bits 2, 10, 14 and 15 of each CPU. */
    uint16_t cnt[2];
    /** @brief fifo[c] is the send FIFO of CPU c. */
    nds_fifo fifo[2];
    /** @brief The word each CPU received last (what an empty IPCFIFORECV reads). */
    uint32_t last[2];
    /** @brief The IRQ conditions at the last change, for the edges. */
    bool send_cond[2], recv_cond[2];
} nds_ipc;

/** @brief One timer, its counter in bus cycles (GBA timer.c's closed form). */
typedef struct nds_timer {
    uint32_t val;
    uint64_t at;
    uint64_t load;
    uint16_t reload;
    uint8_t ctl;
    uint8_t cpu, n;
    rl_nds *m;
    rl_event ev;
} nds_timer;

/** @brief The ARM9's division and square root unit. */
typedef struct nds_math {
    uint16_t divcnt, sqrtcnt;
    uint64_t numer, denom, result, rem, param;
    uint32_t sqrt_result;
    /** @brief The ticks at which the busy bits clear. */
    uint64_t div_done, sqrt_done;
} nds_math;

/** @brief The display timing (lcd.c). */
typedef struct nds_lcd {
    /** @brief A tick at which a frame started (line 0, dot 0). */
    uint64_t origin;
    /** @brief DISPSTAT of each CPU: the IRQ enables (bits 3 to 5) and LYC (bits 7 to 15). */
    uint16_t stat[2];
    /** @brief The next line edge that requests an interrupt. */
    rl_event ev;
} nds_lcd;

/** @brief Pixels the main memory display FIFO holds. */
#define NDS_FIFO_PX 512u

/**
 * @brief The 3D engine's line hook: fills out with line y of the 3D layer
 * (256 pixels, 18-bit color in bits 0 to 17 and alpha 0 to 31 in bits 24
 * to 28, alpha 0 transparent) and returns true, or returns false when it
 * has no picture.
 */
typedef bool nds_line3d_fn(void *user, unsigned y, uint32_t *out);

/** @brief The display device (disp.c). */
typedef struct nds_disp {
    nds_eng eng[2];
    /** @brief POWCNT1. */
    uint16_t powcnt;
    /** @brief DISPCAPCNT, and true while a capture runs (from line 0 to VBlank). */
    uint32_t capcnt;
    bool capturing;
    /** @brief The main memory display FIFO. */
    uint16_t fifo[NDS_FIFO_PX];
    uint16_t fifo_rd, fifo_n;
    /** @brief The 3D layer of the line, its hook, and whether the hook gave a picture. */
    uint32_t l3d[NDS_W];
    nds_line3d_fn *line3d_fn;
    void *line3d_user;
    bool l3d_on;
    /** @brief The mirror's capture wrote video RAM on the line drawn last. */
    bool cap_wrote;
    /** @brief Forced blank of each engine at each line's render tick (a line shows white two lines on as well). */
    bool fb[2][RL_NDS_LINES];
    /** @brief The next line to process and the tick it starts at. */
    unsigned line;
    uint64_t t0;
    /** @brief The frame being drawn and the last finished one: both screens, top first, 18-bit pixels. */
    uint32_t frame[NDS_W * NDS_H * 2];
    uint32_t last[NDS_W * NDS_H * 2];
    bool have;
    uint64_t frames;
    rl_nds_frame_fn *frame_fn;
    void *frame_user;
    /** @brief True while lines are drawn (the frame hook runs inside). */
    bool busy;
    /** @brief The start of VBlank, which hands over the frame. */
    rl_event ev;
} nds_disp;
/** @brief One DMA channel. */
typedef struct nds_dma_ch {
    /** @brief The registers as written: source and destination address, count and control (the whole 32-bit word). */
    uint32_t sad, dad, cnt;
    /** @brief The working source, destination and remaining units of the transfer. */
    uint32_t src, dst, len;
    /** @brief The tick from which the transfer may run (start delay or trigger tick). */
    uint64_t ready;
    /** @brief Armed: enabled and its start condition met. */
    bool active;
    /** @brief The first unit of a trigger is still to come (it is a nonsequential access). */
    bool first;
    /** @brief The unit that runs next is the second of the trigger. */
    bool after_first;
    /** @brief Units left in the GXFIFO channel's current burst. */
    uint8_t burst;
    /** @brief The unit's read is done and its value latched; its write comes next. */
    bool half;
    uint32_t latch;
} nds_dma_ch;

/** @brief The four DMA channels of one CPU and the engine that runs them one unit at a time. */
typedef struct nds_dma {
    nds_dma_ch ch[4];
    /** @brief DMAxFILL, ARM9 only. */
    uint32_t fill[4];
    /** @brief Runs the next slice of transfers. */
    rl_event ev;
    /** @brief The tick the engine's bus time has reached. */
    uint64_t at;
    /** @brief A main RAM step waits for the other CPU to pass this tick (0 when none). */
    uint64_t retry;
    rl_nds *m;
    uint8_t cpu;
} nds_dma;

/** @brief One NDMA channel of the DSi: the registers as written and the state of the transfer. */
typedef struct nds_ndma_ch {
    uint32_t sad, dad, tcnt, wcnt, bcnt, fdata, cnt;
    /** @brief The working source and destination addresses. */
    uint32_t src, dst;
    /** @brief Words left of the whole transfer (repeat until TCNT) and of the current logical block. */
    uint32_t total, block;
    /** @brief The tick from which the next physical block may run. */
    uint64_t ready;
    /** @brief Enabled and waiting for its start source. */
    bool armed;
    /** @brief A logical block is being transferred. */
    bool active;
} nds_ndma_ch;

/** @brief The four NDMA channels of one CPU, their arbitration and the engine that runs them one physical block at a time. */
typedef struct nds_ndma {
    uint32_t gcnt;
    nds_ndma_ch ch[4];
    rl_event ev;
    /** @brief The tick the engine's bus time has reached. */
    uint64_t at;
    /** @brief The channel served last (round robin). */
    uint8_t last;
    rl_nds *m;
    uint8_t cpu;
} nds_ndma;

/** @brief What an address decodes to. */
typedef enum nds_kind {
    /** @brief Nothing: reads 0, writes are dropped. */
    NDS_K_NONE,
    /** @brief Memory at nds_where.p. */
    NDS_K_MEM,
    /** @brief A video RAM page where several banks overlap (nds_vram_read_slow). */
    NDS_K_VRAM,
    /** @brief The CPU's I/O registers. */
    NDS_K_IO,
    /** @brief A BIOS region: a high-level stub with no image, reads 0. */
    NDS_K_BIOS,
    /** @brief The GBA slot with no cartridge (open bus). */
    NDS_K_SLOT,
} nds_kind;

/** @brief The decode of one address. */
typedef struct nds_where {
    /** @brief The byte at the aligned address, for NDS_K_MEM; NULL for writes that are dropped. */
    uint8_t *p;
    /** @brief The kind. */
    uint8_t kind;
    /** @brief True for main RAM (the contended region). */
    bool main;
    /** @brief True for an ARM9 TCM hit. */
    bool tcm;
} nds_where;

/** @brief A device of this layer. */
typedef struct nds_dev {
    rl_device dev;
    rl_nds *m;
} nds_dev;

/** @brief One of the sound controller's 16 channels: its registers and its playback (sound.c). */
typedef struct nds_snd_ch {
    /** @brief The registers as written (cnt bit 31 is the busy bit the channel clears). */
    uint32_t cnt, sad, len;
    uint16_t tmr, pnt;
    /** @brief The tick of the timer's next overflow, NDS_NEVER while the timer is stopped. */
    uint64_t next;
    /** @brief The sample the next overflow plays: negative during the start delay. */
    int32_t pos;
    /** @brief Latched at the start: the source address, the sample count and the loop start sample. */
    uint32_t src, total, loop;
    /** @brief The sample the channel puts out now (PCM16 scale), and whether it puts one out at all. */
    int16_t out;
    bool sounding;
    /** @brief The last sample of a one-shot sound plays: the next overflow ends it. */
    bool last;
    /** @brief The start's first period keeps the old sample (the Hold flag). */
    bool held;
    /** @brief The IMA-ADPCM decoder, its state at the loop start, and whether that was saved. */
    int16_t pcm, loop_pcm;
    uint8_t index, loop_index;
    bool loop_saved;
    /** @brief The noise generator of channels 14 and 15. */
    uint16_t lfsr;
} nds_snd_ch;

/** @brief One capture unit: its registers and its progress. */
typedef struct nds_snd_cap {
    uint8_t cnt;
    uint32_t dad, len;
    /** @brief The tick of its timer's next overflow (NDS_NEVER while stopped), the byte offset and the word being filled. */
    uint64_t next;
    uint32_t off, word;
    uint8_t fill;
} nds_snd_cap;

/** @brief Stereo frames the host's sample buffer holds. */
#define NDS_SND_RING 16384u

/** @brief The ARM7's sound controller (0x04000400 to 0x0400051F, sound.c). */
typedef struct nds_sound {
    nds_snd_ch ch[16];
    uint16_t soundcnt, bias;
    nds_snd_cap cap[2];
    /** @brief The tick the unit has reached and the tick of the next output sample. */
    uint64_t at, out_next, dsp_next;
    unsigned dsp_period;
    int16_t dsp_pair[2];
    /** @brief The output samples for the host (interleaved left and right), a ring read by rl_nds_audio_take. */
    int16_t ring[NDS_SND_RING * 2];
    uint32_t rd, n;
    /** @brief Output samples made in all and dropped because the ring was full. */
    uint64_t made, dropped;
    /** @brief Catches up every few milliseconds. */
    rl_event ev;
} nds_sound;

/** @brief KEYCNT of each CPU and the host's input. */
typedef struct nds_keypad {
    uint16_t cnt[2];
    rl_nds_input in;
} nds_keypad;

/** @brief Sets of the ARM9's instruction (8 KiB) and data (4 KiB) caches: four ways of 32-byte lines. */
#define NDS_ICACHE_SETS 64u
#define NDS_DCACHE_SETS 32u
/** @brief ARM9 cycles of a cache hit (half a bus cycle at 67 MHz, GBATEK; a quarter at 134 MHz). */
#define NDS_CACHE_HIT_TICKS 1u
/**
 * @brief Ticks at the end of an ARM9 write to main RAM that the CPU does not wait for: the console's uncached STR
 * takes 14 ticks where the RAM is busy 18 (a write buffer drains one STR each 18).
 */
#define NDS_MAIN_WRITE_POSTED 4u

/** @brief Entries of the ARM9's write buffer. */
#define NDS_WB_ENTRIES 8u

/** @brief Region attributes of a 4 KiB page: instruction cacheable, data cacheable, bufferable. */
enum { NDS_ATTR_IC = 1, NDS_ATTR_DC = 2, NDS_ATTR_WB = 4 };

/** @brief The tags of one ARM9 cache (sized for the larger one). */
typedef struct nds_cache_side {
    uint32_t tag[NDS_ICACHE_SETS][4];
    uint8_t valid[NDS_ICACHE_SETS];
    uint8_t dirty[NDS_ICACHE_SETS];
    /** @brief The round-robin counter: the way the next fill replaces. */
    uint8_t next;
} nds_cache_side;

/** @brief The ARM9's caches, write buffer and region attributes (cache.c). */
typedef struct nds_cache_state {
    nds_cache_side i, d;
    /** @brief The pseudo-random replacement's state. */
    uint32_t lfsr;
    /** @brief The write buffer: the tick each entry is written by, oldest first, and the last one's. */
    uint64_t wb_done[NDS_WB_ENTRIES];
    uint8_t wb_head, wb_n;
    uint64_t wb_last;
    /** @brief NDS_ATTR_ bits per 4 KiB page from the protection regions (the highest region wins). */
    uint8_t attr[1u << 20];
    /** @brief The instruction cache line the last code fill replaced, with bit 0 set (0 when it replaced none). */
    uint32_t i_evicted;
} nds_cache_state;

/** @brief The DSi's SCFG registers and the new shared WRAM mapping (scfg.c, nwram in mem.c). */
typedef struct nds_dsi {
    bool on, ntr;
    /** @brief SCFG_ROM (ARM7 view; the ARM9's SCFG_A9ROM is its low two bits). */
    uint32_t rom;
    /** @brief SCFG_EXT9 without its read-only mirror bits, and SCFG_EXT7 as the ARM7 sets it. */
    uint32_t ext9, ext7;
    uint16_t clk9, clk7, rst, jtag, mc, insert_delay, pwroff_delay, wl, op;
    /** @brief First tick when a requested slot power-off reads as complete. */
    uint64_t mc_off_at;
    /** @brief 1 while the ARM9 runs at 134 MHz (SCFG_CLK bit 0): its clock counts half ticks (nds_scfg_clock). */
    uint8_t fast9;
    /** @brief MBK1 to MBK5 as one byte per bank: WRAM-A0 to A3, B0 to B7, C0 to C7. */
    uint8_t slot[20];
    /** @brief MBK6 to MBK8 of each CPU, and MBK9. */
    uint32_t win[2][3], mbk9;
} nds_dsi;

/** @brief The DSi's I2C bus (i2c.c): its registers, the byte in flight and the BPTWL power micro behind it. */
typedef struct nds_i2c {
    /** @brief I2C_CNT as written (bits 0 to 2, 4 to 6) and the ack of the last data write. */
    uint8_t cnt;
    uint8_t data;
    /** @brief A start was sent and no stop yet, and the device the address byte named answers. */
    bool started, present;
    /** @brief The register the next byte of the BPTWL reads or writes, and whether an index byte set it in this transaction. */
    uint8_t index;
    bool indexed;
    /** @brief The tick the byte in flight ends (NDS_NEVER when idle), the I2C_DATA and ack it leaves, and its end event. */
    uint64_t end;
    uint8_t out, ack;
    rl_event ev;
    /** @brief The BPTWL register file, the power button's state and its hold timer. */
    uint8_t reg[256];
    bool down, reset_req;
    rl_event hold, watchdog;
} nds_i2c;

/** @brief The touch screen controller in its DSi mode (tsc_dsi.c). */
typedef struct nds_tsc {
    /** @brief The SPI protocol is the DSi's page and index one; false is the NDS compatibility mode (spi.c). */
    bool dsi;
    uint8_t page, index;
    bool read;
    /** @brief The pen state the program last saw in the buffer page, and a change it has not seen. */
    bool pen_seen, changed, held_pen;
    uint8_t held_x, held_y, buffer_lo;
    double adc_gain;
    uint64_t beep_at, beep_until;
    unsigned beep_period;
    double beep_phase, beep_gain[2];
    uint8_t regs[256][128];
} nds_tsc;

/** @brief The microphone interface and SNDEXCNT (mic.c). */
typedef struct nds_mic {
    uint16_t cnt, sndex;
    uint32_t fifo[16];
    uint8_t head, count;
    /** @brief The first sample of a word in the making. */
    uint16_t half;
    bool half_full, overrun;
    uint32_t last;
    rl_event ev;
} nds_mic;

/** @brief GPIO, GPIO_WIFI and the console ID (gpio.c). */
typedef struct nds_gpio {
    uint8_t out, dir, edge, enable, in;
    uint8_t ext;
    uint16_t wifi;
    uint64_t id;
} nds_gpio;

/** @brief One memory card behind the SD/MMC host (sdmmc.c): its storage and its protocol state. */
typedef struct nds_sdcard {
    rl_nds_blockdev *dev;
    /** @brief The card is an MMC (the onboard eMMC) rather than an SD card. */
    bool mmc;
    /** @brief Block addressing (SDHC, or an eMMC in sector mode); else byte addresses (SDSC, a small eMMC). */
    bool block;
    /** @brief The card state of GBATEK's CSR bits 9 to 12, the RCA, the pending APP_CMD, the block length, the bus width. */
    uint8_t state;
    uint16_t rca;
    bool app;
    uint32_t blocklen;
    uint8_t width;
    /** @brief OCR busy bit: the card finished its power-up (ACMD41 or CMD1). */
    bool ready;
    /** @brief CSR error bits not reported yet, and the blocks the last write wrote. */
    uint32_t errors;
    uint32_t written;
    uint16_t mmc_blocks;
    uint8_t ext_hs;
    /** @brief Writes not flushed yet, and the tick of the last one. */
    bool unflushed;
    uint64_t wrote_at;
} nds_sdcard;

/** @brief The SD/MMC host controller at 0x04004800 (sdmmc.c). */
typedef struct nds_sdmmc {
    uint16_t cmd, port, stop, blkcnt16, blklen16, clk, option, data_ctl, soft, card_irq_ctl, card_irq_stat, card_irq_mask;
    uint16_t data32_irq, blklen32, blkcnt32, unk_f2, unk_f4;
    uint32_t param, irq_stat, irq_mask, ext_irq_mask, err;
    uint16_t resp[8];
    nds_sdcard card[2];
    /** @brief The IRQ line (IRQ_STATUS against IRQ_MASK) and the DATA32 flags as last seen: IF2 bit 8 rises on an edge. */
    bool line, rx32, tx32;
    /** @brief The pending command's selected card, completion tick, response kind and timeout state. */
    uint64_t cmd_at;
    uint8_t cmdcard, rkind;
    bool timeout;
    uint32_t rval[4];
    rl_event ev_cmd;
    /** @brief The pending data block or read-start timeout, with its deadline (NDS_NEVER when none). */
    uint64_t data_at;
    rl_event ev_data;
    bool read_timeout;
    /** @brief The data transfer: its card, direction, the blocks left (0 for no limit), the next sector or byte address. */
    bool active, reading, last;
    uint8_t xcard;
    uint32_t left;
    uint64_t addr;
    /** @brief A register's data (SCR, SD status, EXT_CSD, switch status, written block count) rather than storage. */
    bool regdata;
    /** @brief A successful eMMC storage read and the provenance of this NDMA beat only. */
    bool emmc_block, fifo_word, forwarding;
    /** @brief The FIFO: one block, its length and the bytes the CPU has moved (pos), and whether it holds a block. */
    uint8_t buf[512];
    uint32_t len, pos;
    bool full;
} nds_sdmmc;

/** @brief The AES engine at 0x04004400 (aes.c): its FIFOs and counters, and no key of any kind. */
typedef struct nds_aes {
    uint32_t cnt;
    uint32_t blkcnt;
    /** @brief The key slot AES_CNT bit 24 applied last. */
    uint8_t slot;
    uint32_t wr[16], rd[16];
    uint8_t wr_head, wr_n, rd_head, rd_n;
    /** @brief Payload words still to pass through in the running operation. */
    uint32_t left;
} nds_aes;

/** @brief The MT9V113 register window and I2C address/data assembler. */
typedef struct nds_sensor {
    uint16_t reg[0x2000], addr, word;
    uint8_t mcu[0x8000], phase;
} nds_sensor;

enum { NDS_CAMERA_WIDTH = 640, NDS_CAMERA_HEIGHT = 480 };

typedef struct nds_camera {
    nds_sensor sensor[2];
    uint8_t device;
    uint16_t module, ctrl;
    uint32_t start, end, first, last, width, line, rows, words, pos;
    unsigned height, top, batch_y;
    bool mirror;
    rl_event event;
    struct {
        unsigned width, height;
        uint8_t rgb[NDS_CAMERA_WIDTH * NDS_CAMERA_HEIGHT * 3];
    } image;
} nds_camera;

void nds_dsp_reset(rl_nds *m);
void nds_dsp_store(rl_nds *m, unsigned offset, unsigned size);
void nds_dsp_sample(rl_nds *m, int16_t pair[2]);
void nds_dsp_clock(rl_nds *m, uint64_t now);
uint32_t nds_dsp_read(rl_nds *m, uint32_t off, bool peek, uint64_t now);
void nds_dsp_write(rl_nds *m, uint32_t off, uint32_t v, uint32_t mask, uint64_t now);
void nds_camera_reset(rl_nds *m);
bool nds_camera_select(rl_nds *m, uint8_t device);
uint8_t nds_camera_byte(rl_nds *m, bool read, uint8_t data);
uint32_t nds_camera_read(rl_nds *m, uint32_t off, bool peek);
void nds_camera_write(rl_nds *m, uint32_t off, uint32_t v, uint32_t mask, uint64_t now);

typedef struct nds_sdio {
    uint32_t host[128], address, remaining, block_size, blocks_left;
    uint8_t cia[512], mail_tx[2048], mail_rx[4096];
    uint16_t mail_written, mail_read, mail_left;
    uint8_t mail_last, radio_count[8], radio_count_mask, radio_error, radio_mask, radio_error_mask;
    uint8_t radio_services;
    bool radio_booted, radio_wmi;
    bool selected, write, increment, function, irq, infinite, card_irq;
} nds_sdio;

void nds_sdio_reset(rl_nds *m);
void nds_sdio_poke(rl_nds *m, uint64_t now);
uint32_t nds_sdio_read(rl_nds *m, uint32_t off, bool peek, uint64_t now);
void nds_sdio_write(rl_nds *m, uint32_t off, uint32_t v, uint32_t mask, uint64_t now);

typedef struct nds_dsidev {
    nds_sdio sdio;
    nds_camera camera;
    struct nds_dsp {
        rl_teak_cpu cpu;
        const rl_teak_image *image;
        unsigned pages;
        uint8_t mapping[8];
        rl_event event;
        uint16_t cfg, addr;
        uint16_t tx[16], rx[16], tx_addr[16], tx_space[16];
        unsigned head, tail, written, filled, left;
        bool posted;
    } dsp;
    struct nds_teak_writes {
        uint32_t seen[0x40000 / 32];
        uint32_t fifo[0x20000 / 32];
        bool bound;
    } teak_writes;
    nds_i2c i2c;
    nds_tsc tsc;
    nds_mic mic;
    int16_t (*mic_sample)(void *user, uint32_t rate);
    void *mic_user;
    nds_gpio gpio;
    nds_sdmmc sd;
    nds_aes aes;
} nds_dsidev;

/** @brief Original DS wireless registers, RAM and emulated RF oscillator. */
typedef struct nds_wifi {
    rl_event ev;
    uint64_t count, compare, last;
    uint32_t phase;
    uint16_t ports[0x2F8 / 2], ram[0x2000 / 2], random, tx_slot, tx_addr;
    uint32_t tx_left;
    bool tx_failed;
    uint8_t bb[0x69], cmd_phase;
} nds_wifi;

/** @brief The machine. */
struct rl_nds {
    uint8_t main[RL_NDS_DSI_MAIN_SIZE];
    uint8_t nwram[NDS_NWRAM_SIZE];
    nds_dsi dsi;
    /** @brief The address mask of main RAM at 0x02000000: 4 MiB on the DS and in the DSi's 4 MiB mode, else 16 MiB. */
    uint32_t main_mask;
    uint8_t swram[RL_NDS_SWRAM_SIZE];
    uint8_t wram7[RL_NDS_WRAM7_SIZE];
    uint8_t itcm[RL_CP15_ITCM_SIZE];
    uint8_t dtcm[RL_CP15_DTCM_SIZE];
    uint8_t pal[RL_NDS_PAL_SIZE];
    uint8_t oam[RL_NDS_OAM_SIZE];
    uint8_t vram[RL_NDS_VRAM_SIZE];
    /** @brief The renderer: its log and its mirror, a machine of which only the display's state is used (disp.c). */
    struct rl_render *render;
    rl_nds *vid;
    /** @brief Register file stubs of the registers no device models yet, per CPU. */
    uint8_t regs[2][NDS_REGS];

    rl_sched *sched;
    rl_nds_wifi_send_fn *wifi_send;
    rl_nds_wifi_reset_fn *wifi_reset;
    void *wifi_user;
    /** @brief The scheduler has these two CPUs only (nds_order may skip a call while the other is ahead). */
    bool pair;
    rl_sched_cpu *cpu[2];
    struct {
        uint64_t period;
        uint32_t addr, value;
    } poll7;

    rl_arm32_cp15 cp15;
    rl_arm32_tcm tcm;
    nds_cache_state cache;

    uint8_t wramcnt;
    /** @brief EXMEMCNT of the ARM9 and the ARM7's own bits 0 to 6. */
    uint16_t exmem[2];
    uint8_t postflg[2];
    /** @brief VRAMCNT_A to VRAMCNT_I (WRAMCNT sits between G and H in the I/O map). */
    uint8_t vramcnt[NDS_BANKS];
    /** @brief VRAMSTAT of the ARM7: bit 0 for C, bit 1 for D given to it. */
    uint8_t vramstat;
    /** @brief The page tables of the video RAM views. */
    nds_vpage vpg[NDS_VPAGES];
    nds_vview vview[NDS_VIEWS];
    /** @brief RCNT (ARM7 word offset 0x134, low half): a register file that starts at 0x8000. */
    uint16_t rcnt;
    /** @brief The ARM7 wrote HALTCNT: the store ends in a halt. */
    bool halt_req;
    /** @brief The debug port hook (rl_nds_set_debug_hook) and its argument. */
    rl_nds_debug_fn *debug_fn;
    void *debug_user;
    /** @brief The CPU waits in rl_nds_halt. */
    bool halted[2];
    /** @brief A HALTCNT halt of the CPU found nothing that could wake it (rl_nds_halt_lost). */
    bool halt_lost[2];

    /** @brief One bit per NDS_LINE bytes of code memory (NDS_WATCH_*): lifted code was checked against it. */
    uint8_t watch[NDS_WATCH_LINES / 8];
    /** @brief Writes to watched lines so far (rl_nds_code_epoch). */
    uint64_t code_epoch;

    nds_irq irq[2];
    nds_ipc ipc;
    nds_timer tm[2][4];
    nds_math math;
    nds_lcd lcd;
    nds_disp disp;
    nds_dma dma[2];
    nds_ndma ndma[2];
    nds_keypad pad;
    nds_cart cart;
    /** @brief Optional AUXSPI backend; its lifetime spans cartridge resets. */
    rl_nds_slot1_device slot1;
    bool slot1_selected;
    rl_event slot1_ireq;
    /** @brief Debounce completion for a DSi Slot-1 insertion. */
    rl_event slot1_insert;
    nds_spi spi;
    nds_dsidev dd;
    const rl_teak_upload *teak_images;
    /** @brief The stop hook and the first stop's reason (empty while none). */
    rl_nds_stop_fn *stop_fn;
    void *stop_user;
    char stop_why[256];
    nds_rtc rtc;
    nds_sound snd;
    nds_gx gx;
    /** @brief POWCNT2 (ARM7 0x04000304, bits 0 and 1) and WIFIWAITCNT (0x04000206, all 16 bits). */
    uint8_t powcnt2;
    uint16_t wifiwait;
    nds_wifi wifi;

    /** @brief The tick from which main RAM is free, and who booked it last (NDS_RAM_...). */
    uint64_t ram_free;
    uint8_t ram_side;
    /** @brief The tick the ARM9's last bus data access ended. */
    uint64_t bus9_end;
    /**
     * @brief The ARM9's uncached code fetches (rl_nds_code_cost): the word read last (1 when none), the target of a
     * refill whose second fetch comes next (with bit 0 set; 0 when none), and the end and cost of the last fetch
     * that read a word while no data access followed (end 0 when none).
     */
    uint32_t fetch9_word;
    uint32_t fetch9_refill;
    uint64_t fetch9_end;
    unsigned fetch9_cost;
    /** @brief What the last rl_nds_code_cost tells the hot lines (rl_nds_code_lines). */
    uint32_t fetch9_add, fetch9_drop;
    bool fetch9_flush;
    /** @brief The ARM9's last instruction TCM data access opened an LDM or STM: its second word costs one more. */
    bool itcm_multi;
    /** @brief The ARM9's last TCM data access was a single-word store to the instruction TCM, ended at itcm_store_end. */
    bool itcm_store;
    uint64_t itcm_store_end;
    /**
     * @brief The ARM7's code burst in main RAM: the last fetch's name (rl_nds_code_cost7), the address the burst
     * fetches next, the tick its last fetch ended and its fetches so far (at most 255).
     */
    uint32_t burst7_name;
    uint32_t burst7_next;
    uint64_t burst7_end;
    uint8_t burst7_len;
    /** @brief The tick the ARM7's last write to work RAM ended, while no other access followed (WRAM7_WRITE_N). */
    uint64_t wram7_write_end;
    rl_nds_costs costs;

    nds_dev d_io;
    nds_dev d_disp;
};

/** @brief The low size bytes set (size 1, 2 or 4). */
static inline uint32_t nds_mask(unsigned size) { return size >= 4 ? UINT32_MAX : (1u << (8 * size)) - 1u; }

/** @brief A little-endian load of size bytes at p. */
static inline uint32_t nds_ld(const uint8_t *p, unsigned size)
{
    if (size == 4)
        return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
    if (size == 2)
        return (uint32_t)p[0] | (uint32_t)p[1] << 8;
    uint32_t v = 0;
    for (unsigned i = 0; i < size; i++)
        v |= (uint32_t)p[i] << (8 * i);
    return v;
}

/** @brief A little-endian store of size bytes of v at p. */
static inline void nds_st(uint8_t *p, unsigned size, uint32_t v)
{
    if (size == 4) {
        p[0] = (uint8_t)v;
        p[1] = (uint8_t)(v >> 8);
        p[2] = (uint8_t)(v >> 16);
        p[3] = (uint8_t)(v >> 24);
        return;
    }
    for (unsigned i = 0; i < size; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}

/**
 * @brief The tick of cpu now (0 before rl_nds_attach): the first tick the bus can see it at, so an ARM9 at 134 MHz part
 * way into a tick is at the tick's end.
 */
static inline uint64_t nds_now(const rl_nds *m, unsigned cpu)
{
    if (!m->cpu[cpu])
        return 0;
    if (cpu == RL_NDS_ARM9 && m->dsi.fast9)
        return rl_sched_now_inline(m->cpu[cpu]) + (rl_sched_part_inline(m->cpu[cpu]) ? 1u : 0u);
    return rl_sched_now_inline(m->cpu[cpu]);
}
/**
 * @brief Charges ticks of bus time to cpu: the CPU's clock moves to its tick plus ticks (an ARM7 charge is rounded up
 * to whole cycles; an ARM9 at 134 MHz part way into a tick ends at the tick's edge, two cycles a tick).
 */
static inline void nds_charge(rl_nds *m, unsigned cpu, uint64_t ticks)
{
    if (!m->cpu[cpu] || ticks == 0)
        return;
    if (cpu == RL_NDS_ARM9 && m->dsi.fast9)
        rl_sched_stall_inline(m->cpu[cpu], rl_sched_cycles_to_inline(m->cpu[cpu], nds_now(m, cpu) + ticks));
    else
        rl_sched_stall_inline(m->cpu[cpu], cpu == RL_NDS_ARM9 ? ticks : (ticks + 1) / 2);
}

/**
 * @brief Charges cycles of the ARM9's core: a TCM access, a cache hit, a write buffer entry, a BIOS loop. A cycle is a
 * tick at 67 MHz and half a tick at 134 MHz (SCFG_CLK bit 0).
 *
 * coverage: nds/dsi scfg.clk.arm9
 */
static inline void nds_core9(rl_nds *m, uint64_t cycles)
{
    if (m->cpu[RL_NDS_ARM9] && cycles)
        rl_sched_stall_inline(m->cpu[RL_NDS_ARM9], cycles);
}

/** @brief The ARM9's cycle count, for gaps measured in its own cycles (0 before rl_nds_attach). */
static inline uint64_t nds_cycles9(const rl_nds *m) { return m->cpu[RL_NDS_ARM9] ? rl_sched_cycles_inline(m->cpu[RL_NDS_ARM9]) : 0; }

/** @brief The ARM9's TCM byte at addr for this kind of access, or NULL when the access goes to the bus (ITCM over DTCM; load mode sends reads to the bus). */
static inline uint8_t *nds_tcm(rl_nds *m, uint32_t addr, bool code, bool write)
{
    const rl_arm32_tcm *t = &m->tcm;
    if (t->itcm_on && addr < t->itcm_size && (write || !t->itcm_load))
        return &m->itcm[addr & (RL_CP15_ITCM_SIZE - 1)];
    if (!code && t->dtcm_on && (uint64_t)(addr - t->dtcm_base) < t->dtcm_size && (write || !t->dtcm_load))
        return &m->dtcm[addr & (RL_CP15_DTCM_SIZE - 1)];
    return NULL;
}

/** @brief The watch line of the code memory byte p, or -1 when p is not in code memory. */
int nds_watch_line(const rl_nds *m, const uint8_t *p);
/** @brief Bytes from rl_nds.pal to the end of rl_nds.vram: what the display reads of memory. */
#define NDS_VID_SPAN (RL_NDS_PAL_SIZE + RL_NDS_OAM_SIZE + RL_NDS_VRAM_SIZE)
/** @brief Puts a store of size bytes at offset off of the display's memory in the render log (disp.c). */
void nds_disp_log_store(rl_nds *m, uint32_t off, unsigned size);
/** @brief Puts a write of VRAMCNT of bank b in the render log. */
void nds_disp_log_vramcnt(rl_nds *m, unsigned b, uint8_t v);
/** @brief Starts the renderer of m on mirror, a machine as rl_nds_create leaves it. 0 or -1. */
int nds_disp_open(rl_nds *m, rl_nds *mirror);
/** @brief Applies what the render log holds and stops the renderer. */
void nds_disp_close(rl_nds *m);

/**
 * @brief A store of size bytes at p: moves the code epoch when they are in a watched line, and puts a store to
 * palette, OAM or video RAM in the render log.
 */
static inline void nds_watch_store(rl_nds *m, const uint8_t *p, unsigned size)
{
    uintptr_t in = (uintptr_t)p - (uintptr_t)m->main;
    if (in >= RL_NDS_DSI_MAIN_SIZE) {
        uintptr_t code = (uintptr_t)p - (uintptr_t)(m->nwram + 0x40000);
        if (code < 0x40000 && m->teak_images)
            nds_dsp_store(m, (unsigned)code, size);
        uintptr_t vid = (uintptr_t)p - (uintptr_t)m->pal;
        if (vid < NDS_VID_SPAN && m->render)
            nds_disp_log_store(m, (uint32_t)vid, size);
    }
    int l = in < RL_NDS_DSI_MAIN_SIZE ? NDS_WATCH_MAIN + (int)(in / NDS_LINE) : nds_watch_line(m, p);
    if (l >= 0 && (m->watch[l >> 3] >> (l & 7) & 1u))
        m->code_epoch++;
}

/** @brief nds_decode of every address but main RAM's. */
nds_where nds_decode_other(rl_nds *m, unsigned cpu, uint32_t addr, bool code, bool write);
/** @brief Decodes addr (aligned) for cpu; code true for an instruction fetch, write for a store. */
static inline nds_where nds_decode(rl_nds *m, unsigned cpu, uint32_t addr, bool code, bool write)
{
    if (addr >> 24 == 0x02 && (cpu != RL_NDS_ARM9 || !nds_tcm(m, addr, code, write)))
        return (nds_where){.p = &m->main[addr & m->main_mask], .kind = NDS_K_MEM, .main = true};
    return nds_decode_other(m, cpu, addr, code, write);
}
/** @brief True when a byte store of cpu at addr is dropped (the ARM9's palette, video RAM and OAM take halfwords and words only). */
bool nds_drops_byte(unsigned cpu, uint32_t addr);
/** @brief True when the display can see a store of cpu at addr (the ARM9's palette, video RAM and OAM). */
static inline bool nds_seen_by_display(unsigned cpu, uint32_t addr)
{
    unsigned r = addr >> 24;
    return cpu == RL_NDS_ARM9 && r >= 0x05 && r <= 0x07;
}
/** @brief Rebuilds every view's page table from VRAMCNT. */
void nds_vram_rebuild(rl_nds *m);
/** @brief A write of VRAMCNT of bank b. */
void nds_vram_write_cnt(rl_nds *m, unsigned b, uint8_t v);
/** @brief A read of size bytes at addr of view, the OR of every bank that answers it (0 for none). */
uint32_t nds_vram_read_slow(const rl_nds *m, unsigned view, uint32_t addr, unsigned size);
/** @brief A write of size bytes at addr of view to every bank that answers it. */
void nds_vram_write_slow(rl_nds *m, unsigned view, uint32_t addr, unsigned size, uint32_t value);
/** @brief The view the CPU's 0x06xxxxxx address addr goes to. */
unsigned nds_vram_cpu_view(unsigned cpu, uint32_t addr);
/** @brief The first byte of bank b in rl_nds.vram. */
uint8_t *nds_vram_bank(rl_nds *m, unsigned b);
/** @brief The page of view at addr (the address's low bits select it, mirrored over the view). */
static inline const nds_vpage *nds_vram_page(const rl_nds *m, unsigned view, uint32_t addr)
{
    const nds_vview *v = &m->vview[view];
    return &m->vpg[v->first + ((addr >> v->shift) & v->pages)];
}
/** @brief A read of size bytes (1, 2 or 4, aligned) at addr of view, as an engine sees it. */
static inline uint32_t nds_vram_rd(const rl_nds *m, unsigned view, uint32_t addr, unsigned size)
{
    const nds_vpage *pg = nds_vram_page(m, view, addr);
    if (pg->p)
        return nds_ld(pg->p + (addr & m->vview[view].mask), size);
    return pg->banks ? nds_vram_read_slow(m, view, addr, size) : 0;
}

/** @brief Decodes addr for a bus master that has no TCM access (a DMA channel of cpu). */
nds_where nds_decode_bus(rl_nds *m, unsigned cpu, uint32_t addr, bool write);
/** @brief Tests the two Wi-Fi bus windows. */
bool nds_wifi_address(uint32_t addr);
void nds_wifi_reset(rl_nds *m);
void nds_wifi_run(rl_nds *m, uint64_t now);
void nds_wifi_power(rl_nds *m, uint64_t now);
uint32_t nds_wifi_read(rl_nds *m, uint32_t addr, unsigned size, uint64_t now, bool peek);
void nds_wifi_write(rl_nds *m, uint32_t addr, unsigned size, uint32_t value, uint64_t now);
unsigned nds_wifi_wait_ticks(const rl_nds *m, uint32_t addr, unsigned size, bool seq);

/** @brief Rebuilds the GBA slot rows of the cost table from EXMEMCNT. */
void nds_costs_rebuild(rl_nds *m);
/** @brief The open bus value of the GBA slot for cpu at addr. */
uint32_t nds_slot_read(const rl_nds *m, unsigned cpu, uint32_t addr, unsigned size);

/** @brief An I/O read of size bytes at addr of cpu at tick now (any side effect included). */
uint32_t nds_io_read(rl_nds *m, unsigned cpu, uint32_t addr, unsigned size, uint64_t now);
/** @brief An I/O write. */
void nds_io_write(rl_nds *m, unsigned cpu, uint32_t addr, unsigned size, uint32_t value, uint64_t now);
/** @brief Power-on values of the I/O registers. */
void nds_io_reset(rl_nds *m);
/** @brief Adds the I/O device to the scheduler and maps both CPUs' I/O. */
int nds_io_attach(rl_nds *m);

/** @brief Power-on state of both interrupt controllers. */
void nds_irq_reset(rl_nds *m);
/** @brief Recomputes cpu's IRQ input and wake condition after a change at tick. */
void nds_irq_update(rl_nds *m, unsigned cpu, uint64_t tick);
/** @brief Sets bits in cpu's IF at tick. */
void nds_irq_set(rl_nds *m, unsigned cpu, uint32_t bits, uint64_t tick);
/** @brief Raises bits of the ARM7's IF2 at tick (DSi mode and SCFG_EXT7 bit 8 only). */
void nds_irq2_set(rl_nds *m, uint32_t bits, uint64_t tick);
/** @brief IME, IE or IF (word offset off). */
uint32_t nds_irq_read(rl_nds *m, unsigned cpu, uint32_t off);
/** @brief A write of the mask bits of v to IME, IE or IF (acknowledge) at tick now. */
void nds_irq_write(rl_nds *m, unsigned cpu, uint32_t off, uint32_t v, uint32_t mask, uint64_t now);

/** @brief Power-on state of IPCSYNC and the FIFOs. */
void nds_ipc_reset(rl_nds *m);
/** @brief IPCSYNC, IPCFIFOCNT or IPCFIFORECV (which pops) at word offset off. */
uint32_t nds_ipc_read(rl_nds *m, unsigned cpu, uint32_t off, uint64_t now);
/** @brief nds_ipc_read for a debugger: the receive FIFO's front word without taking it. */
uint32_t nds_ipc_peek(rl_nds *m, unsigned cpu, uint32_t off);
/** @brief A write of the mask bits of v to IPCSYNC, IPCFIFOCNT or IPCFIFOSEND. */
void nds_ipc_write(rl_nds *m, unsigned cpu, uint32_t off, uint32_t v, uint32_t mask, uint64_t now);

/** @brief True when cpu's bus access at addr reaches state the other CPU shares (rl_nds_ordered without the TCMs). */
static inline bool nds_shared(unsigned cpu, uint32_t addr)
{
    unsigned r = addr >> 24;
    if (cpu == RL_NDS_ARM9)
        return (r >= 0x02 && r <= 0x04) || (r >= 0x08 && r <= 0x0A);
    if (r == 0x03)
        return addr < 0x03800000u;
    return r == 0x02 || r == 0x04 || r == 0x06 || (r >= 0x08 && r <= 0x0A);
}
/** @brief Waits until the other CPU is past cpu in the order (rl_sched_order); nothing before rl_nds_attach. */
void nds_order(rl_nds *m, unsigned cpu);
/** @brief Sets the CPUs' ranks from EXMEMCNT bit 15. */
void nds_ranks(rl_nds *m);

/** @brief Who booked main RAM last: a CPU, or a CPU's DMA (NDS_RAM_DMA + the CPU). */
enum { NDS_RAM_CPU9 = RL_NDS_ARM9, NDS_RAM_CPU7 = RL_NDS_ARM7, NDS_RAM_DMA = 2 };
/** @brief True when EXMEMCNT bit 15 gives cpu (and its DMA) main RAM first. */
bool nds_ram_first(const rl_nds *m, unsigned cpu);
/**
 * @brief Before a main RAM access of cpu at its tick (after nds_order): runs the other CPU's DMA up to that tick,
 * and, when the other CPU comes first, waits as long as the RAM is busy, letting the other side take it each
 * time it frees up (bus.c).
 */
void nds_ram_wait(rl_nds *m, unsigned cpu);
/** @brief Where cpu's next main RAM access may start: its tick, for the ARM9 the bus clock edge at or before it. */
uint64_t nds_ram_pos(const rl_nds *m, unsigned cpu);
/** @brief The tick from which main RAM takes a new access: ram_free, and after an ARM7 access its precharge. */
uint64_t nds_ram_busy(const rl_nds *m);
/** @brief Raises or lowers cpu's wake line after IE & IF changed; a halted CPU's clock moves to the wake tick. */
void nds_wake_line(rl_nds *m, unsigned cpu);
/** @brief Routes the wake lines and sets the masks and ranks. */
int nds_order_attach(rl_nds *m);

/** @brief Power-on state of the display timing. */
void nds_lcd_reset(rl_nds *m);
/** @brief Starts the display at line 0 at the ARM9's current tick and posts its first edge. */
void nds_lcd_attach(rl_nds *m);
/** @brief The position in the frame at tick t, in ticks from line 0 dot 0. */
uint64_t nds_lcd_pos(const rl_nds *m, uint64_t t);
/** @brief DISPSTAT (bits 0 to 15) and VCOUNT (bits 16 to 24) of cpu at tick now. */
uint32_t nds_lcd_read(const rl_nds *m, unsigned cpu, uint64_t now);
/** @brief A write of the mask bits of v to cpu's DISPSTAT and VCOUNT word at tick now. */
void nds_lcd_write(rl_nds *m, unsigned cpu, uint32_t v, uint32_t mask, uint64_t now);
/** @brief A DMA channel's start timing changed at tick now: posts the line edges the VBlank and HBlank starts need. */
void nds_lcd_dma_changed(rl_nds *m, uint64_t now);

/** @brief Power-on state of the display. */
void nds_disp_reset(rl_nds *m);
/** @brief Adds the display device to the scheduler. */
int nds_disp_add(rl_nds *m);
/** @brief Lines the display up with the display timing at tick now and posts the start of VBlank. */
void nds_disp_resync(rl_nds *m, uint64_t now);
/** @brief Draws every line whose render tick is at or before to (nothing when called from inside the frame hook). */
void nds_disp_catch_up(rl_nds *m, uint64_t to);
/** @brief Brings the display to tick now through the scheduler (before a write it could see). */
void nds_disp_sync(rl_nds *m, uint64_t now);
/** @brief True when the ARM9's I/O word at off belongs to the display (both engines, capture, the FIFO, POWCNT1). */
bool nds_disp_reg(unsigned cpu, uint32_t off);
/** @brief A display register word. */
uint32_t nds_disp_read(rl_nds *m, uint32_t off);
/** @brief A write of the mask bits of v to a display register word. */
void nds_disp_write(rl_nds *m, uint32_t off, uint32_t v, uint32_t mask);
/** @brief Sets the 3D engine's line hook (NULL: the 3D layer is transparent). */
void nds_disp_set_3d(rl_nds *m, nds_line3d_fn *fn, void *user);

/** @brief Power-on state of the 3D engine (gpu3d_fifo.c). */
void nds_gx_reset(rl_nds *m);
/** @brief Power-on state of the geometry engine's matrices, viewport and depths (gpu3d_geo.c). */
void nds_gx_geo_reset(rl_nds *m);
/** @brief Starts the 3D engine's clock at the ARM9's current tick. */
void nds_gx_attach(rl_nds *m);
/** @brief True when the ARM9's I/O word at off belongs to the 3D engine (DISP3DCNT and 0x320 to 0x6A3). */
bool nds_gx_reg(unsigned cpu, uint32_t off);
/** @brief A 3D engine register word at tick now. */
uint32_t nds_gx_read(rl_nds *m, uint32_t off, uint64_t now);
/** @brief nds_gx_read for a debugger: the geometry engine as it last ran, not run to now. */
uint32_t nds_gx_peek(rl_nds *m, uint32_t off, uint64_t now);
/** @brief A write of the mask bits of v to a 3D engine register word at tick now (GXFIFO and the command ports queue commands). */
void nds_gx_write(rl_nds *m, uint32_t off, uint32_t v, uint32_t mask, uint64_t now);
/** @brief Runs the geometry engine's queue up to tick to. */
void nds_gx_run(rl_nds *m, uint64_t to);
/** @brief The cycles of command cmd from GBATEK's table (0 for an invalid one). */
unsigned nds_gx_cycles(uint8_t cmd);
/** @brief Runs command cmd with its parameters p at tick start; returns the cycles it takes (gpu3d_geo.c). */
unsigned nds_gx_exec(rl_nds *m, uint8_t cmd, const uint32_t *p, uint64_t start);
/** @brief Starts GXFIFO DMA at tick now when the FIFO is less than half full (after a channel is enabled or ends a burst). */
void nds_gx_dma_check(rl_nds *m, uint64_t now);
/** @brief The tick the last store to a full FIFO waits until (0 for none), and clears it. */
uint64_t nds_gx_stall(rl_nds *m);
/** @brief The IF bits the 3D engine holds set at tick now (the GXFIFO interrupt while its condition holds). */
uint32_t nds_gx_irq_hold(rl_nds *m, uint64_t now);
/** @brief The rendering engine's work at display line `line` (its render tick when): the frame start and one line (gpu3d_render.c). */
void nds_gx_line(rl_nds *m, unsigned line, uint64_t when);
/** @brief The display's 3D line hook: line y of the finished 3D layer. */
bool nds_gx_line3d(void *user, unsigned y, uint32_t *out);

/** @brief Power-on state of the eight timers. */
void nds_timer_reset(rl_nds *m);
/** @brief Starts the timers' clocks at the CPUs' current ticks. */
void nds_timer_attach(rl_nds *m);
/** @brief TMxCNT_L (counter) and TMxCNT_H (control) of word offset off at tick now. */
uint32_t nds_timer_read(rl_nds *m, unsigned cpu, uint32_t off, uint64_t now);
/** @brief A write of the mask bits of v to the reload and control of word offset off at tick now. */
void nds_timer_write(rl_nds *m, unsigned cpu, uint32_t off, uint32_t v, uint32_t mask, uint64_t now);

/** @brief Power-on state of the math unit. */
void nds_math_reset(rl_nds *m);
/** @brief A math unit register at word offset off at tick now (the busy bits are time-dependent). */
uint32_t nds_math_read(rl_nds *m, uint32_t off, uint64_t now);
/** @brief A write of the mask bits of v to a math unit register; control and parameter writes start the unit. */
void nds_math_write(rl_nds *m, uint32_t off, uint32_t v, uint32_t mask, uint64_t now);

/** @brief Power-on state of both DMA engines. */
void nds_dma_reset(rl_nds *m);
/** @brief Starts the engines' clocks at the CPUs' current ticks. */
void nds_dma_attach(rl_nds *m);
/** @brief DMA registers (word offset off, 0xB0 to 0xEF) at tick now. */
uint32_t nds_dma_read(rl_nds *m, unsigned cpu, uint32_t off);
/** @brief A write of the mask bits of v to a DMA register at tick now; enabling an immediate channel starts it. */
void nds_dma_write(rl_nds *m, unsigned cpu, uint32_t off, uint32_t v, uint32_t mask, uint64_t now);
/**
 * @brief If cpu has a DMA transfer that may run now, the CPU waits on the bus until it is done (called before a
 * bus access of cpu, with its clock at the access).
 */
void nds_dma_wait(rl_nds *m, unsigned cpu);
/** @brief Runs cpu's DMA transfers whose next unit starts by tick t (a main RAM access of the other CPU at t). */
void nds_dma_catch_up(rl_nds *m, unsigned cpu, uint64_t t);
/** @brief True when a channel of cpu is armed (the CPU's bus accesses may have to wait). */
static inline bool nds_dma_live(const rl_nds *m, unsigned cpu)
{
    for (unsigned i = 0; i < 4; i++)
        if (m->dma[cpu].ch[i].active)
            return true;
    return false;
}

/** @brief One access's end tick, as a DMA transfer is charged it (dma.c). */
uint64_t nds_dma_access(rl_nds *m, unsigned cpu, uint32_t addr, unsigned size, bool seq, bool main, uint64_t t, unsigned extra);

/** @brief SCFG_EXT9 and SCFG_EXT7 bit 16: the CPU may use the NDMA registers. */
#define NDS_EXT_NDMA 0x10000u

/** @brief NDMA start modes that have a source in the machine (the same numbers on both CPUs; HBLANK is the ARM9's). */
enum {
    NDS_NDMA_TIMER0 = 0,
    NDS_NDMA_CARD = 4,
    NDS_NDMA_VBLANK = 6,
    NDS_NDMA_HBLANK = 7,
    NDS_NDMA_DISPSYNC = 8,
    NDS_NDMA_GXFIFO = 0xA,
};

static inline bool nds_ndma_has(uint32_t off) { return off >= 0x4100u && off < 0x4174u; }
/** @brief Power-on state of both NDMA engines. */
void nds_ndma_reset(rl_nds *m);
/** @brief Starts the engines' clocks at the CPUs' current ticks. */
void nds_ndma_attach(rl_nds *m);
/** @brief An NDMA register (word offset off, 0x4100 to 0x4170) as cpu reads it; 0 unless DSi mode and its SCFG_EXT bit 16. */
uint32_t nds_ndma_read(rl_nds *m, unsigned cpu, uint32_t off);
/** @brief A write of the mask bits of v to an NDMA register at tick now. */
void nds_ndma_write(rl_nds *m, unsigned cpu, uint32_t off, uint32_t v, uint32_t mask, uint64_t now);
/** @brief The start source mode of cpu fires at tick: every armed channel of that mode runs one logical block. */
void nds_ndma_start(rl_nds *m, unsigned cpu, unsigned mode, uint64_t tick);
void nds_ndma_stop(rl_nds *m, unsigned cpu, unsigned mode);
/** @brief True when a channel of cpu is enabled with start mode mode. */
bool nds_ndma_waits(const rl_nds *m, unsigned cpu, unsigned mode);
/** @brief Cancels in-flight ARM7 SDMMC blocks without a completion interrupt. */
void nds_ndma_abort_sdmmc(rl_nds *m);

/** @brief Start timings of the DMA channels (the channel's mode bits), per CPU (GBATEK "DS DMA Transfers"). */
enum {
    NDS_DMA9_IMMEDIATE = 0,
    NDS_DMA9_VBLANK = 1,
    NDS_DMA9_HBLANK = 2,
    NDS_DMA9_DISPLAY_START = 3,
    NDS_DMA9_MAIN_DISPLAY = 4,
    NDS_DMA9_CARD = 5,
    NDS_DMA9_GBA_SLOT = 6,
    NDS_DMA9_GXFIFO = 7,
    NDS_DMA7_IMMEDIATE = 0,
    NDS_DMA7_VBLANK = 1,
    NDS_DMA7_CARD = 2,
    /** @brief Mode 3 of channels 0 and 2: the wireless interrupt. */
    NDS_DMA7_WIRELESS = 3,
    /** @brief Mode 3 of channels 1 and 3: the GBA slot (the same mode value as NDS_DMA7_WIRELESS, other channels). */
    NDS_DMA7_GBA_SLOT = 8 | 3,
};
/**
 * @brief A start condition of timing (NDS_DMA9_* for the ARM9, NDS_DMA7_* for
 * the ARM7) happens at tick: every enabled channel of cpu set to that timing
 * transfers its count (the display lane raises VBLANK, HBLANK, DISPLAY_START
 * and MAIN_DISPLAY, the 3D lane GXFIFO, the cartridge CARD itself). A channel
 * that is still running ignores the trigger.
 */
void nds_dma_start(rl_nds *m, unsigned cpu, unsigned timing, uint64_t tick);
/** @brief True when an enabled channel of cpu starts on timing (it may be running now). */
bool nds_dma_waits(const rl_nds *m, unsigned cpu, unsigned timing);

/** @brief KEYINPUT with KEYCNT (word offset 0x130) of cpu, or EXTKEYIN with its neighbor RCNT (0x134, ARM7). */
uint32_t nds_keypad_read(rl_nds *m, unsigned cpu, uint32_t off);
/** @brief A write of the mask bits of v to KEYCNT (word offset 0x130, the upper half). */
void nds_keypad_write(rl_nds *m, unsigned cpu, uint32_t v, uint32_t mask, uint64_t now);
/** @brief EXTKEYIN as the ARM7 reads it. */
uint16_t nds_extkeyin(const rl_nds *m);

/** @brief Power-on state of the ARM7's system registers. */
void nds_sys_reset(rl_nds *m);
/** @brief Puts the DSi registers and the new shared WRAM mapping back to their reset values (scfg.c). */
void nds_scfg_reset(rl_nds *m);
/** @brief Sets the ARM9's clock rate from SCFG_CLK bit 0 (134 MHz in DSi mode only), at once. */
void nds_scfg_clock(rl_nds *m);
/** @brief True for the offsets (from 0x04000000) of the SCFG and MBK window, 0x4000 to 0x4063. */
static inline bool nds_scfg_has(uint32_t off) { return off >= 0x4000u && off < 0x4064u; }
/** @brief The SCFG or MBK word at off (word aligned) as cpu reads it; 0 in DS mode or behind SCFG_EXT bit 31. */
uint32_t nds_scfg_read(rl_nds *m, unsigned cpu, uint32_t off);
/** @brief A write of the lanes of mask to the SCFG or MBK word at off. */
void nds_scfg_write(rl_nds *m, unsigned cpu, uint32_t off, uint32_t v, uint32_t mask);
/** @brief The new shared WRAM at addr for cpu: true when a window covers it, *p its byte or NULL for zero fill. */
bool nds_nwram_at(rl_nds *m, unsigned cpu, uint32_t addr, uint8_t **p);
/** @brief True when the ARM7 register at word offset off is one of nds_sys_*. */
bool nds_sys_has(uint32_t off);
/** @brief POWCNT2, BIOSPROT, WIFIWAITCNT (half of word 0x204) or a sound register at word offset off, at tick now. */
uint32_t nds_sys_read(rl_nds *m, uint32_t off, uint64_t now);
/** @brief A write of the mask bits of v to one of them at tick now. */
void nds_sys_write(rl_nds *m, uint32_t off, uint32_t v, uint32_t mask, uint64_t now);

/** @brief Power-on state of the sound controller. */
void nds_snd_reset(rl_nds *m);
/** @brief Starts the sound controller's clock at the ARM7's current tick and posts its catch-up. */
void nds_snd_attach(rl_nds *m);
/** @brief Runs the channels, the captures and the mixer up to tick to. */
void nds_snd_run(rl_nds *m, uint64_t to);
/** @brief A sound register (word offset 0x400 to 0x51C) at tick now. */
uint32_t nds_snd_read(rl_nds *m, uint32_t off, uint64_t now);
/** @brief nds_snd_read for a debugger: the sound unit as it last ran. */
uint32_t nds_snd_peek(const rl_nds *m, uint32_t off);
/** @brief A write of the mask bits of v to a sound register at tick now (a start bit that goes from 0 to 1 starts). */
void nds_snd_write(rl_nds *m, uint32_t off, uint32_t v, uint32_t mask, uint64_t now);

/** @brief Empties the caches and the write buffer and reads the regions. */
void nds_cache_reset(rl_nds *m);
/** @brief Rebuilds the page attributes after a protection unit change. */
void nds_cache_mpu(rl_nds *m);
/** @brief The NDS_ATTR_ bits of addr with the cache enables of the control register. */
static inline unsigned nds_cache_attr(const rl_nds *m, uint32_t addr)
{
    uint32_t c = m->cp15.control;
    if (!(c & RL_CP15_MPU))
        return 0;
    unsigned a = m->cache.attr[addr >> 12];
    if (!(c & RL_CP15_ICACHE))
        a &= ~(unsigned)NDS_ATTR_IC;
    if (!(c & RL_CP15_DCACHE))
        a &= ~(unsigned)NDS_ATTR_DC;
    return a;
}
/** @brief The way of cache side c whose set s holds tag t, or -1. */
static inline int nds_cache_find(const nds_cache_side *c, unsigned s, uint32_t t)
{
    for (unsigned w = 0; w < 4u; w++)
        if (c->valid[s] >> w & 1u && c->tag[s][w] == t)
            return (int)w;
    return -1;
}
/** @brief The miss of nds_cache_read: a line fill after the write buffer drains (and the write-back of a dirty victim). Returns false. */
bool nds_cache_fill(rl_nds *m, uint32_t addr, bool code);
/**
 * @brief Charges a cached read of addr: a hit, or a line fill after the write buffer drains (and the write-back of a
 * dirty victim). A data hit costs nothing beyond its instruction's cycle but for a further word of an LDM (seq).
 * Returns true for a hit.
 */
static inline bool nds_cache_read(rl_nds *m, uint32_t addr, bool code, bool seq)
{
    unsigned sets = code ? NDS_ICACHE_SETS : NDS_DCACHE_SETS;
    if (nds_cache_find(code ? &m->cache.i : &m->cache.d, (addr / 32u) % sets, addr / 32u / sets) < 0)
        return nds_cache_fill(m, addr, code);
    if (code || seq)
        nds_core9(m, NDS_CACHE_HIT_TICKS);
    return true;
}
/**
 * @brief A store hit of addr in the data cache: true when the line is there and write_back is set (it becomes
 * dirty; seq charges a further word's tick), false when the store goes to the write buffer.
 */
static inline bool nds_cache_write_hit(rl_nds *m, uint32_t addr, bool write_back, bool seq)
{
    nds_cache_side *c = &m->cache.d;
    unsigned s = (addr / 32u) % NDS_DCACHE_SETS;
    int w = nds_cache_find(c, s, addr / 32u / NDS_DCACHE_SETS);
    if (w < 0 || !write_back)
        return false;
    c->dirty[s] |= (uint8_t)(1u << w);
    if (seq)
        nds_core9(m, NDS_CACHE_HIT_TICKS);
    return true;
}
/** @brief Queues a buffered write of ticks bus time to addr, stalling while the buffer is full. */
void nds_cache_buffer(rl_nds *m, uint32_t addr, unsigned ticks);
/** @brief Waits until the write buffer is empty (before an access that goes to the bus). */
void nds_cache_before_bus(rl_nds *m);
/** @brief A CP15 c7 cache operation (MCR key, value). */
void nds_cache_op(rl_nds *m, uint32_t key, uint32_t v);

/** @brief The access cost in ticks of cpu (kind RL_NDS_CODE or RL_NDS_DATA) at addr. */
unsigned nds_cost(const rl_nds *m, unsigned cpu, unsigned kind, uint32_t addr, unsigned size, bool seq);
/** @brief A read on the bus of cpu without its TCMs (a DMA's view) at tick now; no cost. */
uint32_t nds_bus_load(rl_nds *m, unsigned cpu, uint32_t addr, unsigned size, uint64_t now, bool *main);
/** @brief The write twin of nds_bus_load. */
void nds_bus_store(rl_nds *m, unsigned cpu, uint32_t addr, unsigned size, uint32_t value, uint64_t now, bool *main);

/** @brief The scheduler address of cpu's I/O address addr: the ARM7's registers sit 4 GiB above the ARM9's. */
static inline uint64_t nds_io_key(unsigned cpu, uint32_t addr) { return (uint64_t)cpu << 32 | addr; }


/** @brief The registers of the DSi ARM7 control devices: word offsets 0x4500 (I2C), 0x4600 and 0x4604 (microphone), 0x4700 (SNDEXCNT), 0x4C00 and 0x4C04 (GPIO), 0x4D00 to 0x4D08 (console ID). */
bool nds_dsidev_has(uint32_t off);
/** @brief The word at off as the ARM7 reads it (a peek takes nothing from the microphone FIFO). */
uint32_t nds_dsidev_read(rl_nds *m, uint32_t off, uint64_t now, bool peek);
/** @brief A write of the mask bits of v at off. */
void nds_dsidev_write(rl_nds *m, uint32_t off, uint32_t v, uint32_t mask, uint64_t now);
/** @brief Power-on state of all of them. */
void nds_dsidev_reset(rl_nds *m);
/** @brief Hooks their events into the scheduler. */
void nds_dsidev_attach(rl_nds *m);
/** @brief The BPTWL reset state, and the bus (i2c.c). */
void nds_i2c_reset(rl_nds *m);
void nds_i2c_attach(rl_nds *m);
uint32_t nds_i2c_read(rl_nds *m, uint64_t now);
void nds_i2c_write(rl_nds *m, uint32_t v, uint32_t mask, uint64_t now);
/** @brief The power and volume buttons changed from before to now at tick (DSi mode). */
void nds_i2c_buttons(rl_nds *m, const rl_nds_input *before, const rl_nds_input *now, uint64_t tick);
/** @brief The TSC in DSi mode: one SPI byte at position pos of a transfer. */
uint8_t nds_tsc_byte(rl_nds *m, unsigned pos, uint8_t in, uint64_t now);
void nds_tsc_reset(rl_nds *m);
void nds_tsc_pen_edge(rl_nds *m);
bool nds_tsc_mic_enabled(const rl_nds *m);
int16_t nds_tsc_adc_gain(const rl_nds *m, int16_t sample);
void nds_tsc_beep_mix(const rl_nds *m, uint64_t now, int16_t *left, int16_t *right);
/** @brief The microphone interface (mic.c). */
void nds_mic_reset(rl_nds *m);
void nds_mic_attach(rl_nds *m);
uint32_t nds_mic_read(rl_nds *m, uint32_t off, bool peek);
void nds_mic_write(rl_nds *m, uint32_t off, uint32_t v, uint32_t mask, uint64_t now);
/** @brief GPIO (gpio.c): re-reads the inputs and raises the IF2 bit of each enabled edge. */
void nds_gpio_reset(rl_nds *m);
uint32_t nds_gpio_read(rl_nds *m, uint32_t off);
void nds_gpio_write(rl_nds *m, uint32_t off, uint32_t v, uint32_t mask, uint64_t now);
/** @brief Sets the external level of GPIO bit n (0 to 7) and evaluates the edge. */
void nds_gpio_ext(rl_nds *m, unsigned n, bool level, uint64_t tick);
/** @brief A short low pulse on the BPTWL's interrupt line (GPIO33[2]). */
void nds_gpio_pulse_power(rl_nds *m, uint64_t tick);
/** @brief Powers the console off through the hook once (the SPI power management device's bit, or the held power button). */
void nds_spi_power_off(rl_nds *m, uint64_t now);

/** @brief SCFG_EXT7 bits 20 to 23: access to the microphone, SNDEXCNT, I2C and GPIO registers. */
enum { NDS_EXT7_MIC = 1u << 20, NDS_EXT7_SNDEX = 1u << 21, NDS_EXT7_I2C = 1u << 22, NDS_EXT7_GPIO = 1u << 23 };
/** @brief SCFG_ROM bit 10: the console ID is hidden from the ARM7. */
#define NDS_ROM_NOID 0x400u
/** @brief IF2 bits of the I2C and microphone interrupts, and the NDMA start mode of the microphone. */
enum { NDS_IE2_I2C = 1u << 13, NDS_IE2_MIC = 1u << 14, NDS_NDMA_MIC = 0xC };
/** @brief SCFG_EXT7 bits 17 and 18: access to the AES and the SD/MMC registers. */
enum { NDS_EXT7_AES = 1u << 17, NDS_EXT7_SDMMC = 1u << 18 };
/** @brief IF2 bits of the SD/MMC host and the AES engine, and the ARM7's NDMA start modes of SD/MMC, AES in and AES out. */
enum { NDS_IE2_SDMMC = 1u << 8, NDS_IE2_AES = 1u << 12, NDS_NDMA_SDMMC = 0x8, NDS_NDMA_AES_IN = 0xA, NDS_NDMA_AES_OUT = 0xB };

/** @brief The SD/MMC host (sdmmc.c): registers at word offsets 0x4800 to 0x49FC. */
void nds_sdmmc_reset(rl_nds *m);
void nds_sdmmc_clock(rl_nds *m, bool run, uint64_t now);
void nds_sdmmc_attach(rl_nds *m);
uint32_t nds_sdmmc_read(rl_nds *m, uint32_t off, uint64_t now, bool peek);
void nds_sdmmc_write(rl_nds *m, uint32_t off, uint32_t v, uint32_t mask, uint64_t now);
/** @brief An NDMA logical block of start mode 08h ended at t: the next one starts when the FIFO is ready. */
void nds_sdmmc_poke(rl_nds *m, uint64_t t);
/** @brief The eMMC is attached and SD_CARD_PORT_SELECT selects it: the eMMC data path of the AES pass-through. */
bool nds_sdmmc_on_emmc(const rl_nds *m);
/** @brief Closes both slots' storage. */
void nds_sdmmc_free(rl_nds *m);
/** @brief The AES engine (aes.c): registers at word offsets 0x4400 to 0x44FC. */
void nds_aes_reset(rl_nds *m);
uint32_t nds_aes_read(rl_nds *m, uint32_t off, uint64_t now, bool peek);
void nds_aes_write(rl_nds *m, uint32_t off, uint32_t v, uint32_t mask, uint64_t now);
/** @brief An NDMA logical block of start mode 0Ah or 0Bh ended at t. */
void nds_aes_poke(rl_nds *m, uint64_t t);
/** @brief Stops the machine once: keeps why and calls the stop hook. */
void nds_stop(rl_nds *m, const char *why);
/** @brief A host folder as a FAT volume (fatdir.c): one FAT32 partition for the SD card, or the NAND's two partitions. */
rl_nds_blockdev *nds_fatdir_open(const char *path, bool nand, char *err, size_t errlen);

#endif

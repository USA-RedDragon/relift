/**
 * @file ps1_int.h
 * @brief The machine's state, shared by its files (mem.c and the devices).
 */
#ifndef RELIFT_PS1_INT_H
#define RELIFT_PS1_INT_H

#include "ps1.h"

#include <relift/sched.h>

/** @brief One root counter: its registers, the cycle they are current at and whether its one-shot interrupt fired. */
typedef struct ps1_timer {
    uint16_t counter;
    uint16_t target;
    uint32_t mode;
    uint64_t at;
    bool fired;
    bool synced; /* sync mode 3: the blank has occurred once */
} ps1_timer;

/** @brief One DMA channel's registers. */
typedef struct ps1_dma {
    uint32_t madr;
    uint32_t bcr;
    uint32_t chcr;
} ps1_dma;

/** @brief The GPU's command side: GPUSTAT's stored bits, the GP0 command being gathered and the state GP1 reads back. */
typedef struct ps1_gpu {
    uint32_t stat;
    uint32_t cmd[RL_PS1_GPU_CMD_MAX];
    uint32_t n;
    uint32_t need;
    bool polyline;
    uint32_t upload_left;
    uint32_t read_left;
    uint32_t gpuread;
    bool allow_texdisable;
    uint32_t env[4];
    uint32_t flip;
    uint32_t xfer_x, xfer_y, xfer_w, xfer_h, xfer_i;
    uint32_t disp_x, disp_y, hrange, vrange;
    bool hrange_written, vrange_written;
    uint64_t drawn;
    uint64_t busy_until;
    /* Queued complete packets, with their start time and FIFO word cost. */
    uint64_t fifo_start[16];
    uint8_t fifo_words[16];
    uint32_t fifo_n;
    rl_event event;
} ps1_gpu;

/** @brief The drive's timed actions (ps1_cdrom.due). */
/* Spin-up precedes an acknowledge due at the same cycle. */
enum { CD_SPUN_UP, CD_ACK, CD_SECOND, CD_SEEKED, CD_SECTOR, RL_PS1_CD_ACTIONS };
/** @brief Responses the controller can hold waiting for their interrupt. */
#define RL_PS1_CD_QUEUE 8

/** @brief A response waiting for its interrupt: INT type, bytes, and for INT1 the sector slot it offers. */
typedef struct ps1_cd_response {
    uint8_t type;
    uint8_t len;
    uint8_t sector;
    uint8_t bytes[16];
} ps1_cd_response;

/** @brief An envelope's step counter (ADSR or a volume sweep). */
typedef struct ps1_env {
    uint32_t counter;
} ps1_env;

/** @brief One voice: its ADPCM position and decoder history, the samples of the block (3 of the last block, then 28), pitch counter, envelope and current volumes. */
typedef struct ps1_voice {
    uint32_t addr;
    uint32_t counter;
    uint8_t flags;
    uint8_t shift;
    uint8_t weight;
    int32_t old;
    int32_t older;
    int16_t ring[32];
    uint32_t wpos;
    uint32_t rpos;
    int32_t avail;
    uint32_t loop;
    bool loop_written;
    int16_t env;
    uint8_t phase;
    uint8_t hold;
    ps1_env adsr;
    ps1_env vol_env[2];
    int32_t vol[2];
} ps1_voice;

/** @brief Stereo frames the output stream holds before it drops the oldest. */
#define RL_PS1_SPU_OUT 4096u

/** @brief The SPU: its registers by halfword, sound RAM, the data FIFO, the transfer address, STATX and the steps taken. */
typedef struct ps1_spu {
    uint16_t regs[0x200];
    uint8_t ram[RL_PS1_SPU_RAM];
    uint16_t fifo[32];
    uint32_t fhead;
    uint32_t nfifo;
    uint32_t addr;
    uint16_t statx;
    uint64_t steps;
    uint64_t xfer_at;
    bool dreq;
    bool syncing;
    ps1_voice voice[24];
    uint32_t endx;
    uint32_t kon_pending;
    uint32_t koff_pending;
    uint32_t noise_div;
    uint32_t noise_cnt;
    uint16_t noise_level;
    ps1_env main_env[2];
    int32_t main_vol[2];
    int16_t out[RL_PS1_SPU_OUT][2];
    uint32_t out_head;
    uint32_t out_n;
    uint64_t out_dropped;
    uint32_t rev_addr;
    uint32_t capture_pos;
    void (*sink)(void *user, int16_t l, int16_t r);
    void *sink_user;
    int32_t rev_in[2][39];
    int32_t rev_out[2][39];
    rl_event event;
} ps1_spu;

/** @brief Stereo frames of CD audio the queue holds before it drops the oldest. */
#define RL_PS1_CDAUDIO_FRAMES 8192u

/** @brief A 44100 Hz CD audio frame, before the ATV volumes, and whether it is XA (ADPCTL mutes XA only). */
typedef struct ps1_cd_frame {
    int16_t l;
    int16_t r;
    bool xa;
} ps1_cd_frame;

/** @brief CD audio: the frame queue the SPU drains, and the XA decoder's history, zigzag rings and six-step counters. */
typedef struct ps1_cdaudio {
    ps1_cd_frame frame[RL_PS1_CDAUDIO_FRAMES];
    uint32_t head;
    uint32_t n;
    uint64_t dropped;
    int32_t old[2];
    int32_t older[2];
    int16_t ring[2][32];
    uint32_t p_ch[2];
    uint32_t six_ch[2];
} ps1_cdaudio;

/** @brief The CD-ROM controller and drive. */
typedef struct ps1_cdrom {
    rl_ps1_disc *disc;
    rl_event event;
    uint64_t due[RL_PS1_CD_ACTIONS];
    uint32_t smap_count;
    uint8_t smap_last;
    uint8_t smap_coding;
    uint8_t index;
    uint8_t cmd;
    bool busy;
    uint8_t param[16];
    uint32_t nparam;
    uint8_t result[16];
    uint32_t result_len;
    uint32_t result_pos;
    uint32_t result_left;
    uint8_t hintsts;
    uint8_t hintmsk;
    bool irq_line;
    ps1_cd_response queue[RL_PS1_CD_QUEUE];
    uint32_t nqueue;
    uint8_t stat;
    uint8_t mode;
    uint8_t file;
    uint8_t channel;
    bool muted;
    uint32_t target;
    bool target_set;
    uint32_t pos;
    uint32_t head; /* Last successfully sought or read sector. */
    uint8_t after_seek;
    bool seek_plain;
    uint8_t second;
    uint8_t second_bytes[8];
    bool shell_open;
    uint16_t scex;
    uint8_t unlock_stage;
    bool unlocked;
    bool have_header;
    bool have_sector;
    uint8_t header[8];
    uint8_t sector[2][RL_PS1_SECTOR_SIZE];
    uint8_t newest;
    uint8_t int1_sector;
    uint8_t data[0x924];
    uint32_t data_len;
    uint32_t data_pos;
    uint8_t atv[4];
    uint8_t atv_pending[4];
    uint8_t adpctl;
    uint32_t play_track; /* AutoPause stops at the end of this track. */
    uint8_t report_tens; /* Frame tens digit of the last played sector. */
    int32_t scan; /* +1 Forward, -1 Backward, 0 normal */
    ps1_cdaudio audio;
} ps1_cdrom;

/** @brief A device's side of one exchange: the reply bytes it drives on the next transfers and where it is in its command (0 waits for its address, negative ignores the rest). */
typedef struct ps1_sio_dev {
    int32_t phase;
    uint8_t out[130];
    uint32_t len;
    uint32_t idx;
    bool late;
} ps1_sio_dev;

/** @brief A digital pad on a port. */
typedef struct ps1_sio_pad {
    ps1_sio_dev dev;
    bool connected, dualshock, analog, config, locked, configured;
    uint16_t buttons;
    uint8_t sticks[4], motors[6], small, large, command, legacy;
} ps1_sio_pad;

/** @brief A memory card in a slot: data is the host's 128 KiB image, NULL with no card. */
typedef struct ps1_sio_card {
    ps1_sio_dev dev;
    uint8_t *data;
    bool (*can_write)(void *);
    void *write_user;
    uint8_t flag;
    uint8_t cmd;
    uint32_t addr;
    uint8_t xor;
    uint8_t wxor;
    uint32_t n;
    uint8_t pending[130];
    uint64_t dirty;
    uint64_t insertion;
    /* Raw I/O identity is separate from dirty bytes flushed to disk. */
    uint64_t raw_generation;
    uint64_t raw_stamp[RL_PS1_CARD_SIZE / 128];
} ps1_sio_card;

/** @brief The MDEC: its FIFOs, the command being run, its tables and the decode state. */
typedef struct ps1_mdec {
    uint32_t ctrl;
    uint32_t cmd;
    bool busy;
    uint32_t remaining;
    uint32_t widx;
    uint32_t in[32];
    uint32_t in_r, in_n;
    uint32_t out[80];
    uint32_t out_r, out_n;
    uint32_t pix[48];
    uint32_t pix_r, pix_n;
    uint8_t qt[2][64];
    int16_t scale[64];
    int32_t coeff[64];
    uint32_t k;
    uint32_t qscale;
    uint32_t blk;
    int8_t y[64];
    int8_t cb[64];
    int8_t cr[64];
    uint32_t dma_n;
    uint32_t dma_last;
    uint32_t rx_cmd;
    uint32_t rx_left;
    bool running;
    bool stalled;
    bool pend;
    bool cr_wait;
    uint32_t pend_blk;
    uint32_t last_y;
    uint64_t free_at;
    void (*trace)(void *user, uint32_t kind, uint32_t word, int32_t offset);
    void *trace_user;
} ps1_mdec;

/** @brief SIO0, the pad and memory card serial port. */
typedef struct ps1_sio {
    uint16_t mode;
    uint16_t ctrl;
    uint16_t baud;
    uint8_t tx_buf;
    uint8_t shift;
    bool tx_full;
    bool tx_latch;
    bool busy;
    bool ack_low;
    bool irq;
    uint8_t rx[8];
    uint32_t rx_r;
    uint32_t rx_n;
    uint64_t byte_start;
    uint64_t baud_t0;
    uint64_t due[3];
    rl_event event;
    ps1_sio_pad pad[2];
    ps1_sio_pad tap_pad[2][3];
    bool tap_present[2];
    bool tap_addressed[2];
    uint8_t tap_address[2];
    void (*rumble)(void *, uint32_t, uint8_t, uint8_t);
    void *rumble_user;
    struct {
        uint16_t regs[4];
        uint8_t rx[8], head, count;
        bool overrun;
        void (*tx)(void *, uint8_t);
        void *tx_user;
    } sio1;
    ps1_sio_card card[2];
    void (*trace)(void *user, uint8_t out, uint8_t in, uint32_t ack);
    void *trace_user;
} ps1_sio;

struct rl_ps1 {
    uint8_t ram[RL_PS1_RAM_SIZE];
    uint32_t i_stat;
    uint32_t i_mask;
    rl_sched *s;
    rl_sched_cpu *k;
    uint64_t now;
    ps1_timer timer[3];
    rl_event timer_event[3];
    rl_event vblank_event;
    uint64_t vblanks;
    uint64_t vblank_base;
    uint64_t vblank_last;
    uint64_t vblank_n0; /* vblanks counted at the phase origin */
    uint64_t vblank_delay; /* delay after the origin when a shorter frame was already overdue */
    void (*vblank_hook)(void *user, uint64_t count);
    void *vblank_user;
    ps1_dma dma[7];
    rl_ps1_dma_port dma_port[7];
    rl_event dma_event[7];
    bool dma_slicing[7];
    bool dma_in_slice[7];
    ps1_gpu gpu;
    uint64_t gte_ready; /* CPU cycle at which the current command finishes */
    uint16_t vram[1024 * 512];
    rl_ps1_gpu_sink gpu_sink;
    ps1_cdrom cd;
    ps1_spu spu;
    ps1_sio sio;
    ps1_mdec mdec;
    uint32_t dpcr;
    uint32_t dicr;
    uint8_t scratch[RL_PS1_SCRATCH_SIZE];
    uint8_t bios[RL_PS1_BIOS_SIZE];
    const uint8_t *exp1_rom;
    size_t exp1_size;
    uint32_t mc1[9];
    uint32_t ram_size;
    uint32_t cache_ctrl;
    uint32_t icache_tv[1024]; /* Direct-mapped instruction-cache tags with invalid bits. */
    bool isolated;
    rl_ps1_io io;
    rl_ps1_stats stats;
};

/** @brief The CPU's cycle now: the scheduler CPU's, or the time rl_ps1_set_now gave without one. */
uint64_t ps1_now(const rl_ps1 *m);
/** @brief The counters at reset: 0, mode with no interrupt request (bit 10 set). */
void ps1_timers_reset(rl_ps1 *m);
/** @brief Advance timers before changing GPU timing; return the old gate levels as a bitmask. */
uint32_t ps1_timers_video_sync(rl_ps1 *m);
/** @brief Apply any gate changes at the write cycle and recompute deadlines on the new timing. */
void ps1_timers_video_changed(rl_ps1 *m, uint32_t old_blanks);
/** @brief Half clocks per second (twice the NTSC/PAL video clock frequency) of the display mode in GPUSTAT. */
uint64_t ps1_video_hz(const rl_ps1 *m);
/** @brief Half video clocks per line (6825 NTSC, 6810 PAL). */
uint32_t ps1_video_line_cycles(const rl_ps1 *m);
/** @brief Half lines per progressive frame or interlaced field. */
uint32_t ps1_video_frame_half_lines(const rl_ps1 *m);
/** @brief CPU cycles in the given number of half lines (rounded up). */
uint64_t ps1_video_half_lines_to_cpu(const rl_ps1 *m, uint32_t half_lines);
/** @brief Whole video clocks per dot (GPUSTAT horizontal resolution: 10, 8, 5, 4 or 7 for 368). */
uint32_t ps1_video_dot_div(const rl_ps1 *m);
/** @brief GPUSTAT bit 31 value now (interlace field, 480-line interlaced modes only). */
uint32_t ps1_video_field(const rl_ps1 *m);
/** @brief Half video clocks elapsed at CPU cycle c, counted from cycle 0 in the current mode. */
uint64_t ps1_video_cycles(const rl_ps1 *m, uint64_t c);
/** @brief The CPU cycle at which half video clock v has happened (rounded up). */
uint64_t ps1_video_to_cpu(const rl_ps1 *m, uint64_t v);
void ps1_vblank_attach(rl_ps1 *m);
/** @brief Rephase an attached GPU if PAL/NTSC or interlace changes its frame length. */
void ps1_vblank_rephase(rl_ps1 *m, uint32_t old_stat);
/** @brief The vertical blank frame boundaries around cycle c. */
void ps1_vblank_edges(const rl_ps1 *m, uint64_t c, uint64_t *start, uint64_t *next);
/** @brief A read of the timer registers (0x1F801100 to 0x1F80112F). */
bool ps1_timers_read(rl_ps1 *m, uint32_t paddr, uint32_t size, uint32_t *value);
/** @brief A write of the timer registers. */
bool ps1_timers_write(rl_ps1 *m, uint32_t paddr, uint32_t size, uint32_t value);

/** @brief DMA at reset: DPCR 0x07654321, every channel stopped. */
void ps1_dma_reset(rl_ps1 *m);
/** @brief The cycles a transfer of n words takes on DMA channel ch (psx-spx's rates). */
uint64_t ps1_dma_cycles(const rl_ps1 *m, uint32_t ch, uint64_t n);
/** @brief Whether a SyncMode 1 transfer on channel ch waits on its device's requests. */
bool ps1_dma_waiting(const rl_ps1 *m, uint32_t ch);
/** @brief Device ch's DMA request went up: a waiting SyncMode 1 transfer moves its next blocks. */
void ps1_dma_request(rl_ps1 *m, uint32_t ch);
/** @brief A 32-bit read of the DMA registers (0x1F801080 to 0x1F8010F7). */
bool ps1_dma_read(rl_ps1 *m, uint32_t paddr, uint32_t *value);
/** @brief A 32-bit write of the DMA registers; a write that starts a channel runs its transfer. */
bool ps1_dma_write(rl_ps1 *m, uint32_t paddr, uint32_t value);

/** @brief The GPU at reset: GPUSTAT 0x14802000, no command gathered. */
void ps1_gpu_reset(rl_ps1 *m);
/** @brief Draws a whole GP0 command (polygon, line, rectangle, fill or VRAM copy) into VRAM. */
void ps1_gpu_draw(rl_ps1 *m, const uint32_t *words, uint32_t n);
/** @brief The GPU is busy for pixels more pixels at per1024 cycles per 1024 from now (or from when it is free). */
void ps1_gpu_busy(rl_ps1 *m, uint64_t pixels, uint32_t per1024);
/** @brief Starts a CPU-to-VRAM or VRAM-to-CPU transfer from its command's words. */
void ps1_gpu_upload_begin(rl_ps1 *m, const uint32_t *words);
/** @brief One data word of a CPU-to-VRAM transfer. */
void ps1_gpu_upload(rl_ps1 *m, uint32_t word);
/** @brief The next word of a VRAM-to-CPU transfer. */
uint32_t ps1_gpu_download(rl_ps1 *m);
/** @brief Makes the GPU DMA channel 2's device. */
void ps1_gpu_attach(rl_ps1 *m);

/** @brief The CD-ROM controller at reset, with its disc kept: the motor on with a disc, the shell-open bit without. */
void ps1_cdrom_reset(rl_ps1 *m);
/** @brief Makes the CD-ROM controller DMA channel 3's device. */
void ps1_cdrom_attach(rl_ps1 *m);
/** @brief A byte read of the controller's registers (0x1F801800 to 0x1F801803). */
uint8_t ps1_cdrom_read(rl_ps1 *m, uint32_t paddr);
/** @brief A byte write of the controller's registers. */
void ps1_cdrom_write(rl_ps1 *m, uint32_t paddr, uint8_t value);
/** @brief Clears the XA decoder's history and its resampler. */
void ps1_cdaudio_reset(ps1_cdaudio *a);
/** @brief Queues the 588 frames of a CD-DA sector. */
void ps1_cdaudio_cdda(ps1_cdaudio *a, const uint8_t *sector);
/** @brief Decodes an XA-ADPCM sector (raw, 2352 bytes) and queues its frames at 44100 Hz. */
void ps1_cdaudio_xa(ps1_cdaudio *a, const uint8_t *sector);
/** @brief Takes the next CD audio frame with the ATV volumes and mutes applied; false (and zeros) when the queue is empty. */
bool ps1_cdaudio_pop(rl_ps1 *m, int32_t *l, int32_t *r);
/** @brief Prepares GetID's second response for the inserted disc. */
void ps1_cd_getid(rl_ps1 *m);

/** @brief The MDEC at reset: FIFOs empty, tables zero. */
void ps1_mdec_reset(rl_ps1 *m);
/** @brief Makes the MDEC DMA channels 0 and 1's device. */
void ps1_mdec_attach(rl_ps1 *m);
/** @brief A word read of 0x1F801820 (data) or 0x1F801824 (status). */
uint32_t ps1_mdec_read(rl_ps1 *m, uint32_t paddr);
/** @brief A word write of 0x1F801820 (command/parameters) or 0x1F801824 (control). */
void ps1_mdec_write(rl_ps1 *m, uint32_t paddr, uint32_t value);

/** @brief SIO0 at reset: registers zero, every device waiting for its address; pads and cards stay connected. */
void ps1_sio_reset(rl_ps1 *m);
/** @brief A read of the SIO0 registers (0x1F801040 to 0x1F80104F). */
uint32_t ps1_sio_read(rl_ps1 *m, uint32_t paddr, uint32_t size);
/** @brief A write of the SIO0 registers. */
void ps1_sio_write(rl_ps1 *m, uint32_t paddr, uint32_t size, uint32_t value);

/** @brief The SPU at reset: registers and sound RAM zero. */
void ps1_spu_reset(rl_ps1 *m);
/** @brief Makes the SPU DMA channel 4's device. */
void ps1_spu_attach(rl_ps1 *m);
/** @brief Steps the SPU through the specified cycle before changing the CD audio input. */
void ps1_spu_catch_up(rl_ps1 *m, uint64_t when);
/** @brief A halfword read of the SPU's registers. */
uint16_t ps1_spu_read16(rl_ps1 *m, uint32_t paddr);
/** @brief A halfword write of the SPU's registers. */
void ps1_spu_write16(rl_ps1 *m, uint32_t paddr, uint16_t value);
/** @brief An SPU access to sound RAM at byte address a: IRQ9 when it is at the IRQ address. */
void ps1_spu_touch(rl_ps1 *m, uint32_t a);
/** @brief A write to ESA: the reverb buffer address moves to the start of the work area. */
void ps1_spu_reverb_esa(ps1_spu *s);
/** @brief One reverb side (0 left, 1 right) on input sample input; returns the side's output after EVOL. */
int32_t ps1_spu_reverb_side(rl_ps1 *m, uint32_t side, int32_t input);
/** @brief One 44100 Hz step of reverb: takes the reverb inputs, runs this step's side, gives the resampled outputs. */
void ps1_spu_reverb_step(rl_ps1 *m, int32_t in_l, int32_t in_r, int32_t *out_l, int32_t *out_r);
/** @brief Raises IRQ9 when it is enabled and not already flagged. */
void ps1_spu_irq(rl_ps1 *m);
/** @brief Appends a stereo frame to the output stream. */
void ps1_spu_output(ps1_spu *s, int16_t l, int16_t r);
/** @brief The voices and the mix for one 44100 Hz step. */
void ps1_spu_voices_step(rl_ps1 *m);
/** @brief Records a KON or KOFF write (register offset off) for the next step. */
void ps1_spu_key(ps1_spu *s, uint32_t off, uint16_t value);

#endif

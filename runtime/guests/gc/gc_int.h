/**
 * @file gc_int.h
 * @brief The GameCube machine's state, shared by its files.
 */
#ifndef RELIFT_GC_INT_H
#define RELIFT_GC_INT_H

#include "hollywood.h"
#include "wii_ax.h"
#include <stdio.h>

/** @brief One EXI channel's registers. */
typedef struct rl_gc_exi_chan {
    uint32_t csr, mar, len, cr, data;
} rl_gc_exi_chan;

/** @brief EXI: three channels and the IPL chip's transfer state. */
typedef struct rl_gc_exi {
    rl_gc_exi_chan ch[3];
    /** @brief Whether the IPL chip has its command word since the last select. */
    bool ipl_have_cmd;
    /** @brief The IPL chip's command word. */
    uint32_t ipl_cmd;
} rl_gc_exi;

/** @brief DI status, cover, command, DMA and immediate registers, plus pending command. */
typedef struct rl_gc_di {
    FILE *file;
    uint64_t size;
    uint32_t error, stream_start, stream_len;
    uint8_t audio_config;
    bool playing, stopped;
    uint32_t reg[10];
    uint64_t done;
    /* Optical read-ahead, in bytes and time-base ticks. */
    uint64_t head, limit, fill_begin, fill_end;
} rl_gc_di;

void rl_gc_di_update(rl_gc *m);
void rl_gc_si_update(rl_gc *m);
void rl_gc_si_write(rl_gc *m, unsigned i, uint32_t v);
uint32_t rl_gc_si_read(rl_gc *m, unsigned i);
void rl_gc_di_write(rl_gc *m, unsigned i, uint32_t v);

/** @brief Zelda tasks mix in 80-sample blocks; output addresses are planar. */
typedef struct rl_gc_zelda {
    uint32_t voices, pb, output[2];
    /* Counted lists can arrive while waiting for the CPU's frame-end ACK. */
    uint32_t cmd[64], replies[16];
    uint16_t masks[16], current;
    uint8_t used, words, groups, count, frames, frame;
    bool notify, blocked, halted;
    uint16_t gain;
    int16_t bus[13][80];
    int16_t taps[256], afc[32], wave[4][64], sine[128];
    uint32_t reverb;
    bool prepared;
    uint16_t cursor[4];
    int16_t history[4][8];
} rl_gc_zelda;

void rl_gc_zelda_command(rl_gc *m, const uint32_t *cmd);
bool rl_gc_zelda_render(rl_gc *m, unsigned limit);
bool rl_gc_zelda_boot(rl_gc *m, uint32_t hash);
bool rl_gc_zelda_mail(rl_gc *m, uint32_t value);
void rl_gc_zelda_next(rl_gc *m);

void rl_gc_hw_write(rl_gc *m, uint32_t offset, uint32_t value);
uint32_t rl_gc_hw_read(rl_gc *m, uint32_t offset);
void rl_gc_hw_update(rl_gc *m, uint64_t before);

void rl_gc_boot_globals(rl_gc *m);

struct rl_gc {
    rl_gc_model model;
    bool widescreen;
    uint8_t *mem2;
    bool owns_mem2;
    struct rl_wii_ios *ios;
    struct {
        uint32_t reg[128];
        void *user;
        void (*request)(void *, uint32_t);
        void (*poll)(void *);
        uint32_t timer_bias;
        bool armed;
        bool trace; /* debug.ios_trace, read when IOS binds */
        uint64_t (*next)(void *);
        void *next_user;
    } hw;
    rl_gc_zelda zelda;
    rl_wii_ax wii_ax;
    uint8_t dsp_coef[4096];
    bool dsp_coef_loaded;
    /* Per-machine PROCESS undo storage: no large guest-host stack frame or
     * allocation inside rendering. The AX snapshot owns only plain values. */
    struct {
        rl_wii_ax before;
        uint8_t pb[RL_WII_AX_MAX_VOICES][2 * RL_WII_AX_PB_WORDS];
        bool active;
    } wii_ax_transaction;
    /* AX task uploads have ten fields. A single suspended AX context survives
     * intervening tasks until its fingerprint is requested again. */
    rl_wii_ax dsp_suspended_ax;
    uint32_t dsp_suspended_hash, dsp_upload[10];
    unsigned dsp_upload_step;
    rl_gc_di di;
    /** @brief SI channels and transfer RAM, host control indices and the next poll. */
    struct {
        uint32_t reg[64], refs[4][16];
        uint64_t next;
        bool ready, motor[4];
    } si;
    uint8_t *mem1;
    /** @brief Private audio RAM and the completion time of the active ARAM transfer. */
    uint8_t aram[0x1000000];
    uint64_t ar_done;
    uint16_t dsp_control;
    /** @brief AID consumes one MEM1 cache line per eight stereo frames. */
    uint32_t aid_addr, aid_left, aid_rate;
    uint64_t aid_next, aid_start_irq;
    struct rl_audio_out *audio;
    /** @brief Streaming sample counter phase, in eighths of a TB tick. */
    uint64_t ais_phase;
    uint64_t due;
    /** @brief Whether the machine allocated mem1 (rl_gc_create) and frees it. */
    bool owns_mem1;
    rl_gc_exi exi;
    /** @brief EXI slot A raw flash and current chip-select transaction. */
    struct {
        FILE *file;
        uint32_t size, address, pos;
        uint8_t cmd, errors;
        bool irq, programmed;
    } card;
    uint8_t sram[64];
    uint8_t lc[RL_GC_LC_SIZE];
    uint64_t unmapped;
    rl_gc_uart_fn *uart_fn;
    void *uart_user;
    uint8_t *uart;
    size_t uart_len, uart_cap;
    /** @brief PI INTSR and INTMR. */
    uint32_t intsr, intmr;
    /** @brief The real-time clock's seconds since 2000-01-01 at time base 0 (RELIFT_GC_RTC, in Unix seconds, else the host's clock). */
    uint64_t rtc_base;
    /** @brief The time base now, set by the run layer before each device access. */
    uint64_t now;
    /** @brief Whether a DSP mail waits, its value and the time base it arrives at. */
    bool dsp_mail;
    uint32_t dsp_mail_value;
    uint64_t dsp_mail_at;
    /** @brief ROM upload and the active HLE task. */
    uint32_t dsp_image, dsp_hash, dsp_pb, dsp_output;
    uint16_t dsp_command, dsp_len;
    /** @brief Pending AX list size and the cycle-delayed yield interrupt. */
    uint16_t ax_words;
    bool ax_yield;
    uint64_t ax_irq;
    int32_t ax_bus[9][160];
    uint16_t ax_release;
    int16_t dsp_mix[96][2];
    /** @brief The stored registers of the devices not modelled yet (RL_GC_HW_BASE up, 64 KiB). */
    uint8_t stored[0x10000];
    /** @brief Per VI display interrupt DI0 to DI3: the time base of the guest's last write to its high half. */
    uint64_t vi_ack[4];
    rl_gc_scanout_fn *scanout;
    void *scanout_user;
    /** @brief The GPU command stream's sink. */
    rl_gc_gx_fn *gx_fn;
    void *gx_user;
    rl_gc_efb_fn *efb_fn;
    void *efb_user;
    rl_gc_pe_feedback_fn *pe_feedback;
    void *pe_user;
    /** @brief Pending interrupts in the positions of PE_CTRL's write-only acknowledgements. */
    uint8_t pe_status;
    /** @brief CP status bits 0 and 1, individually acknowledged through CP_CLEAR. */
    uint8_t cp_watermarks;
    /** @brief The write gather pipe's pending PI burst. */
    uint8_t gp_buf[32];
    unsigned gp_n;
    /** @brief Whether the guest has set the PI FIFO's write pointer: from then on CP_CR's link bit routes the pipe. */
    bool pi_fifo_set;
};

/** @brief Execute a bounded AX command list from MEM1. */
bool rl_gc_ax_list(rl_gc *m, uint32_t address, unsigned words);
/** @brief Accept one complete CPU mailbox word. */
void rl_gc_dsp_mail(rl_gc *m, uint32_t value);
void rl_gc_dsp_next(rl_gc *m);
/** @brief Return to the DSP boot ROM. */
void rl_gc_dsp_reset(rl_gc *m);
/** @brief Write the DSP control, RAM configuration or DMA registers. */
void rl_gc_dsp_write(rl_gc *m, uint32_t offset, uint16_t v);
/** @brief Update an AI word. The streaming counter is independent of MEM1 DMA. */
void rl_gc_ai_write(rl_gc *m, uint32_t offset, uint32_t value);
/** @brief Advance DMA status and interrupts to the current time base. */
void rl_gc_audio_update(rl_gc *m);
uint64_t rl_gc_audio_due(const rl_gc *m);

/** @brief Whether a falls in EXI's registers. */
bool rl_gc_exi_owns(uint32_t a);
/** @brief An EXI register read (a word-aligned, n 4). */
uint32_t rl_gc_exi_read(rl_gc *m, uint32_t a);
/** @brief An EXI register write (a word-aligned, n 4). */
void rl_gc_exi_write(rl_gc *m, uint32_t a, uint32_t v);
/** @brief Appends a byte to the UART. */
void rl_gc_uart_put(rl_gc *m, uint8_t b);

/** @brief Convert a duration measured in Flipper time-base ticks. */
static inline uint64_t rl_gc_ticks(const rl_gc *m, uint64_t ticks)
{
    return m->model == RL_GC_WII ? ticks * 3 / 2 : ticks;
}

#endif
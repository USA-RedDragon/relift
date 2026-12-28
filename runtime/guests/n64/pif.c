/**
 * @file pif.c
 * @brief The PIF after the high-level boot: its RAM, the joybus command
 * block the CPU leaves there and how the console runs it (the channel
 * parse, the skip, reset and padding codes, the commands run when the
 * block is read back by DMA), and the time the block takes on the wire.
 * The boot handshake with the cartridge's boot chip is not modeled: the
 * high-level boot ends it, and PIF ROM reads are 0 as after the boot's
 * lockout.
 *
 * The block parse, the run, the timing estimate and the CIC-NUS-6105
 * challenge are ported from ares (n64/pif/hle.cpp, io.cpp and pif.cpp,
 * n64/cic/commands.cpp), which carries this notice:
 *
 * Copyright (c) 2004-2025 ares team, Near et al
 *
 * Permission to use, copy, modify, and/or distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */
#include "n64_int.h"

#include <string.h>

enum {
    CMD_BYTE = 0x3F,
    /* coverage: n64/registers 0x1FC007FF:0x01 */
    CMD_JOY = 0x01,
    /* coverage: n64/registers 0x1FC007FF:0x02 */
    CMD_CHALLENGE = 0x02,
    /** Extra Joybus turnaround after boot. */
    CMD_JOY_SLOW = 0x04,
    CHANNELS = 5,
    CHALLENGE_AT = 0x30,
    CHALLENGE_NIBBLES = 30,
};

static uint32_t ld32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static void st32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

void rl_n64_pif_init(rl_n64 *m)
{
    for (unsigned i = 0; i < CHANNELS; i++) {
        m->pif.joy_skip[i] = true;
        m->pif.joy_reset[i] = false;
    }
}

/** @brief Walks the command block and records where each channel's command is. */
/* coverage: n64/modes pif.joybus.frame */
static void joy_parse(rl_n64 *m)
{
    const uint8_t *ram = m->pif_ram;
    uint32_t offset = 0;
    unsigned channel = 0;
    while (channel < CHANNELS && offset < 64) {
        uint8_t send = ram[offset++];
        /* coverage: n64/modes pif.joybus.escape-fe */
        if (send == 0xFE)
            break;
        /* coverage: n64/modes pif.joybus.escape-ff */
        if (send == 0xFF)
            continue;
        /* coverage: n64/modes pif.joybus.escape-00 */
        if (send == 0x00) {
            channel++;
            continue;
        }
        /* coverage: n64/modes pif.joybus.escape-fd */
        if (send == 0xFD) {
            m->pif.joy_reset[channel++] = true;
            continue;
        }
        uint32_t at = offset - 1;
        uint8_t recv = offset < 64 ? ram[offset] : 0;
        offset++;
        send &= 0x3F;
        recv &= 0x3F;
        offset += (uint32_t)send + recv;
        if (offset < 64) {
            m->pif.joy_at[channel] = (uint8_t)at;
            m->pif.joy_skip[channel] = false;
            channel++;
        }
    }
}

/** @brief Runs the commands of the block, channel 4 (the cartridge) first and channel 0 last. */
static void joy_run(rl_n64 *m)
{
    uint8_t *ram = m->pif_ram;
    rl_n64_pad_refresh(m);
    for (int channel = CHANNELS - 1; channel >= 0; channel--) {
        if (m->pif.joy_reset[channel])
            continue;
        if (m->pif.joy_skip[channel])
            continue;
        uint32_t offset = m->pif.joy_at[channel];
        uint8_t send = ram[offset++];
        /* coverage: n64/modes pif.joybus.tx-flags */
        if (send & 0x80)
            continue;
        if (send & 0x40)
            continue;
        uint32_t recv_at = offset;
        uint8_t recv = ram[offset] & 0x3F;
        send &= 0x3F;
        ram[offset++] = recv;

        uint8_t input[64] = {0}, output[64] = {0};
        for (unsigned i = 0; i < send; i++)
            input[i] = ram[(offset++) & 63u];

        unsigned status = 0;
        if (channel < 4 && m->pif.pad[channel].present)
            status = rl_n64_pad_comm(m, (unsigned)channel, send, recv, input, output);
        else if (channel == 4)
            status = rl_n64_cart_joybus(m, send, recv, input, output);
        if (!(status & 1))
            /* coverage: n64/modes pif.joybus.rx-flags */
            ram[recv_at] = (uint8_t)(0x80 | recv);
        if (status & 2)
            ram[recv_at] = (uint8_t)(0x40 | recv);
        if (status & 1)
            for (unsigned i = 0; i < recv; i++)
                ram[(offset++) & 63u] = output[i];
    }
}

/**
 * @brief Runs the challenge the program left at PIF RAM 0x30: the flag is
 * cleared first, then the boot chip's 15-byte answer replaces the challenge
 * (GenericHeroGuy/pif-sm5-rom 69dfe40b, pif.sm5.asm, SetChallengeBit and
 * CicChallenge). Only the 6105 and 7105 answer is known; for any other chip
 * the 15 bytes are left as they were.
 * coverage: n64/modes pif.challenge
 */
static void challenge(rl_n64 *m)
{
    static const uint8_t next_key[2][16] = {
        {4, 7, 10, 7, 14, 5, 14, 1, 12, 15, 8, 15, 6, 3, 6, 9},
        {4, 1, 10, 7, 14, 5, 14, 1, 12, 9, 8, 5, 6, 3, 12, 9},
    };
    m->pif_ram[CMD_BYTE] &= (uint8_t)~CMD_CHALLENGE;
    if (m->pif.cic != 6105)
        return;
    unsigned key = 11, table = 0;
    for (unsigned i = 0; i < CHALLENGE_NIBBLES; i++) {
        uint8_t *p = &m->pif_ram[CHALLENGE_AT + i / 2];
        unsigned shift = i % 2 ? 0 : 4;
        unsigned answer = (key + 5u * (*p >> shift & 15u)) & 15u;
        *p = (uint8_t)((*p & ~(15u << shift)) | answer << shift);
        key = next_key[table][answer];
        unsigned high = answer >> 3;
        unsigned low = (high ? ~answer : answer) & 7u;
        unsigned pick = low % 3 == 1 ? high : !high;
        if (table && (answer == 1 || answer == 9))
            pick = 1;
        if (table && (answer == 11 || answer == 14))
            pick = 0;
        table = pick;
    }
}

/**
 * @brief Extra Joybus turnaround (520 us instead of 7 us) in 62.5 MHz RCP cycles, per N64brew PIF-NUS.
 * coverage: n64/registers 0x1FC007FF:0x04
 */
static uint32_t joy_slow_cycles(const rl_n64 *m)
{
    const uint8_t *ram = m->pif_ram;
    if ((ram[CMD_BYTE] & (CMD_JOY_SLOW | CMD_CHALLENGE)) != CMD_JOY_SLOW)
        return 0;
    uint32_t cycles = 0;
    for (unsigned channel = 0; channel < CHANNELS; ++channel)
        if (!m->pif.joy_reset[channel] && !m->pif.joy_skip[channel] && !(ram[m->pif.joy_at[channel]] & 0xC0u))
            cycles += (520u - 7u) * 125u / 2u;
    return cycles;
}

/* coverage: n64/modes si.dma.timing */
uint32_t rl_n64_pif_estimate(const rl_n64 *m)
{
    const uint8_t *ram = m->pif_ram;
    uint32_t cycles = 13600, short_cmds = 0, offset = 0;
    unsigned channel = 0;
    while (offset < 64 && channel < CHANNELS) {
        uint8_t send = ram[offset++];
        if (send == 0xFE) {
            short_cmds++;
            break;
        }
        if (send == 0x00 || send == 0xFD) {
            short_cmds++;
            channel++;
            continue;
        }
        if (send == 0xFF) {
            short_cmds++;
            continue;
        }
        uint8_t recv = offset < 64 ? ram[offset] : 0;
        offset++;
        send &= 0x3F;
        recv &= 0x3F;
        offset += (uint32_t)send + recv;
        if (channel < 4)
            cycles += m->pif.pad[channel].present ? 22000 : 18000;
        else
            cycles += 20000;
        channel++;
    }
    return cycles + 1420 * short_cmds + joy_slow_cycles(m);
}

/** @brief The CPU wrote PIF RAM (a word or a block): a command block flagged for the joybus is parsed. */
static void written(rl_n64 *m)
{
    if (m->pif_ram[CMD_BYTE] & CMD_JOY) {
        m->pif_ram[CMD_BYTE] &= (uint8_t)~CMD_JOY;
        rl_n64_pif_init(m);
        joy_parse(m);
    }
}

void rl_n64_set_cic(rl_n64 *m, uint32_t cic) { m->pif.cic = cic; }

uint32_t rl_n64_pif_read(rl_n64 *m, uint32_t a)
{
    a &= 0x7FFu;
    /* coverage: n64/registers 0x1FC00000 */
    return a < 0x7C0u ? 0 : ld32(m->pif_ram + (a - 0x7C0u));
}

void rl_n64_pif_write(rl_n64 *m, uint32_t a, uint32_t v)
{
    a &= 0x7FFu;
    if (a < 0x7C0u)
        return;
    /* coverage: n64/registers 0x1FC007C0 */
    st32(m->pif_ram + (a - 0x7C0u), v);
    written(m);
}

void rl_n64_pif_dma_read(rl_n64 *m, uint32_t a, uint32_t dram)
{
    if (m->pif_ram[CMD_BYTE] & CMD_CHALLENGE)
        challenge(m);
    else
        joy_run(m);
    for (uint32_t i = 0; i < 64; i += 4)
        rl_n64_wr32(m, dram + i, rl_n64_pif_read(m, a + i));
    rl_n64_code_written(m, dram & (RL_N64_RDRAM_SIZE - 1u), 64);
}

void rl_n64_pif_dma_write(rl_n64 *m, uint32_t a, uint32_t dram)
{
    for (uint32_t i = 0; i < 64; i += 4) {
        uint32_t at = (a + i) & 0x7FFu;
        if (at >= 0x7C0u)
            st32(m->pif_ram + (at - 0x7C0u), rl_n64_rd32(m, dram + i));
    }
    written(m);
}

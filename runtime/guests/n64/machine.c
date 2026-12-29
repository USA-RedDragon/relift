/**
 * @file machine.c
 * @brief The physical memory map and the registers of MI, RI, the RDRAM
 * modules and AI, and what the PIF's boot leaves (the SP and DP registers
 * are sp.c's, SI and the PIF are si.c's and pif.c's).
 *
 * Every register is a word; a narrower access reads the word and takes its
 * bytes, and a narrower write writes its bytes shifted into the word as the
 * CPU's bus puts them out. Before any access outside RDRAM the RSP is
 * brought up to the CPU's tick.
 *
 * Rambus register behavior follows ares n64/rdram, n64/ri and n64/mi.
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

#include <stdlib.h>
#include <string.h>

uint64_t rl_n64_now(const rl_n64 *m) { return m->k ? rl_sched_now(m->k) : 0; }

static void mi_update(rl_n64 *m)
{
    if (!m->s)
        return;
    if (m->mi.intr & m->mi.mask)
        /* coverage: n64/modes vr4300.irq.mi */
        rl_sched_raise(m->s, RL_N64_LINE_MI);
    else
        rl_sched_lower(m->s, RL_N64_LINE_MI);
}

void rl_n64_mi_raise(rl_n64 *m, uint32_t bits)
{
    m->mi.intr |= bits;
    mi_update(m);
}

void rl_n64_mi_lower(rl_n64 *m, uint32_t bits)
{
    m->mi.intr &= ~bits;
    mi_update(m);
}

uint32_t rl_n64_irq_pending(const rl_n64 *m) { return m->mi.intr & m->mi.mask; }

enum {
    RDRAM_CHIP_SIZE = 0x200000u,
    RDRAM_REGS_BASE = 0x03f00000u,
    RDRAM_MIN_INTERVAL = 0x0040c0e0u,
    RI_ACK = 1u,
    RI_OVER = 4u,
};

#define RDRAM_ID_MASK UINT32_C(0xfc80ff80)
#define RDRAM_MODE_MASK UINT32_C(0xefc8c0c0)
#define RDRAM_REFROW_MASK UINT32_C(0xfe080300)

rl_n64 *rl_n64_create(const uint8_t *rom, size_t rom_len)
{
    return rl_n64_create_with_rdram(rom, rom_len, RL_N64_RDRAM_SIZE);
}

rl_n64 *rl_n64_create_with_rdram(const uint8_t *rom, size_t rom_len, uint32_t size)
{
    if (size != RL_N64_RDRAM_BASE_SIZE && size != RL_N64_RDRAM_SIZE)
        return NULL;
    rl_n64 *m = calloc(1, sizeof *m);
    if (!m)
        return NULL;
    m->rdram_size = size;
    m->rdram_block = calloc(1, RL_N64_RDRAM_SIZE + RL_N64_RDRAM_ALIGN);
    if (m->rdram_block)
        m->rdram = (uint8_t *)(((uintptr_t)m->rdram_block + RL_N64_RDRAM_ALIGN - 1u) & ~(uintptr_t)(RL_N64_RDRAM_ALIGN - 1u));
    m->vi.screen = calloc(1, (size_t)640u * 576u * 3u);
    if (!m->rdram || !m->vi.screen) {
        free(m->rdram_block);
        free(m->vi.screen);
        free(m);
        return NULL;
    }
    for (unsigned i = 0; i < m->rdram_size / RDRAM_CHIP_SIZE; ++i) {
        m->rdram_regs[i][0] = 0xb4190010u;
        m->rdram_regs[i][2] = 0x20u;
        m->rdram_regs[i][9] = 0x500u;
    }
    m->rom = rom;
    m->rom_len = rom_len;
    m->mi.intr = RL_N64_IRQ_ALL;
    m->pal = rom_len > 0x3E && strchr("DFHILPSUWXYZ", rom[0x3E]) && rom[0x3E];
    m->mpal = rom_len > 0x3E && rom[0x3E] == 'B';
    rl_n64_sp_init(m);
    rl_n64_pif_init(m);
    rl_n64_cart_init(m);
    rl_n64_pak_declare();
    rl_n64_ai_init(m);
    return m;
}

void rl_n64_destroy(rl_n64 *m)
{
    if (!m)
        return;
    if (m->s) {
        rl_sched_cancel(m->s, &m->pi.done);
        rl_sched_cancel(m->s, &m->vi.line);
        rl_n64_ai_detach(m);
        rl_sched_cancel(m->s, &m->sp.slice);
        rl_sched_cancel(m->s, &m->sp.dma_event);
        rl_n64_si_detach(m);
        rl_n64_cart_detach(m);
    }
    rl_n64_pad_teardown(m);
    rl_n64_pak_free(m);
    rl_n64_dd_free(m);
    free(m->code.state);
    free(m->code.sp_runs);
    free(m->code.owners);
    free(m->code.order);
    free(m->code.filled);
    free(m->rdram_block);
    free(m->vi.screen);
    free(m->ai.ring);
    free(m);
}

int rl_n64_attach(rl_n64 *m, rl_sched *s, rl_sched_cpu *k)
{
    if (!m || !s || !k)
        return -1;
    m->s = s;
    m->k = k;
    rl_n64_pi_attach(m);
    rl_n64_vi_attach(m);
    rl_n64_ai_attach(m);
    rl_n64_sp_attach(m);
    rl_n64_si_attach(m);
    mi_update(m);
    return 0;
}

uint8_t *rl_n64_rdram(rl_n64 *m) { return m->rdram; }

/** @brief The RDRAM line a data line with tag word t at index holds, or NULL for a line outside RDRAM. */
static uint8_t *dline_ram(rl_n64 *m, uint32_t index, uint32_t t)
{
    uint32_t a = (t & RL_N64_DCACHE_TAG) | (index << 4 & 0xFF0u);
    return a < m->rdram_size ? m->rdram + a : NULL;
}

void rl_n64_set_dcache(rl_n64 *m, const uint32_t *tags)
{
    m->dc.tags = tags;
    memset(m->dc.stale, 0, sizeof m->dc.stale);
    for (uint32_t i = 0; tags && i < RL_N64_DCACHE_LINES; i++) {
        uint8_t *line = (tags[i] & RL_N64_DCACHE_VALID) ? dline_ram(m, i, tags[i]) : NULL;
        if (line)
            memcpy(m->dc.ram[i], line, 16);
    }
}

static void repeat_pattern(rl_n64 *m, uint32_t paddr, uint64_t source, bool writeback);

void rl_n64_dline_changed(rl_n64 *m, uint32_t index, uint32_t old, uint32_t now, bool written_back)
{
    index &= RL_N64_DCACHE_LINES - 1u;
    uint8_t *was = (old & RL_N64_DCACHE_VALID) ? dline_ram(m, index, old) : NULL;
    uint8_t *is = (now & RL_N64_DCACHE_VALID) ? dline_ram(m, index, now) : NULL;
    if (was && (old & RL_N64_DCACHE_DIRTY) && written_back && rl_n64_repeat_armed(m)) {
        uint32_t address = (uint32_t)(was - m->rdram);
        uint8_t cached[16];
        memcpy(cached, was, sizeof cached);
        uint64_t pattern = 0;
        for (unsigned i = 8; i < sizeof cached; ++i)
            pattern = (pattern << 8) | cached[i ^ 3u];
        memcpy(was, m->dc.ram[index], sizeof cached);
        repeat_pattern(m, address, pattern, true);
        if (was == is) {
            memcpy(m->dc.ram[index], was, sizeof cached);
            memcpy(was, cached, sizeof cached);
            m->dc.stale[index] = true;
            return;
        }
    }
    if (was && ((old & RL_N64_DCACHE_DIRTY) ? !written_back : m->dc.stale[index]))
        memcpy(was, m->dc.ram[index], 16);
    m->dc.stale[index] = false;
    if (is)
        memcpy(m->dc.ram[index], is, 16);
}

void rl_n64_rdram_get(const rl_n64 *m, uint32_t a, uint8_t *out, uint32_t len)
{
    for (uint32_t i = 0; i < len; i++)
        out[i] = rl_n64_rd8(m, a + i);
}

void rl_n64_rdram_get_cpu(const rl_n64 *m, uint32_t a, uint8_t *out, uint32_t len)
{
    for (uint32_t i = 0; i < len; i++)
        out[i] = rl_n64_cpu_rd8(m, a + i);
}

void rl_n64_rdram_put(rl_n64 *m, uint32_t a, const uint8_t *in, uint32_t len)
{
    for (uint32_t i = 0; i < len; i++)
        rl_n64_wr8(m, a + i, in[i]);
}
uint8_t *rl_n64_spmem(rl_n64 *m) { return m->spmem; }
const rl_n64_stats *rl_n64_get_stats(const rl_n64 *m) { return &m->stats; }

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

static uint32_t mi_read(rl_n64 *m, unsigned i)
{
    switch (i) {
    case 0:
        return m->mi.mode;
    case 1:
        /* coverage: n64/registers 0x04300004 */
        return 0x02020102u;
    case 2:
        /* coverage: n64/registers 0x04300008 */
        return m->mi.intr;
    case 3:
        return m->mi.mask;
    default:
        return 0;
    }
}

/* coverage: n64/registers 0x04300000 */
static void mi_write(rl_n64 *m, unsigned i, uint32_t v)
{
    if (i == 0) {
        m->mi.mode = (m->mi.mode & ~0x7Fu) | (v & 0x7Fu);
        if ((v & 0x180u) == 0x80u)
            m->mi.mode &= ~0x80u;
        if ((v & 0x180u) == 0x100u)
            m->mi.mode |= 0x80u;
        if ((v & 0x600u) == 0x200u)
            m->mi.mode &= ~0x100u;
        if ((v & 0x600u) == 0x400u)
            m->mi.mode |= 0x100u;
        if (v & 0x800u)
            rl_n64_mi_lower(m, RL_N64_IRQ_DP);
        if ((v & 0x3000u) == 0x1000u)
            m->mi.mode &= ~0x200u;
        if ((v & 0x3000u) == 0x2000u)
            m->mi.mode |= 0x200u;
    } else if (i == 3) {
        for (unsigned b = 0; b < 6; b++) {
            if (v & (1u << (2 * b)))
                m->mi.mask &= ~(1u << b);
            if (v & (1u << (2 * b + 1)))
                /* coverage: n64/registers 0x0430000C */
                m->mi.mask |= 1u << b;
        }
        mi_update(m);
    }
}

/** @brief The selector is in MiB units; each 2 MiB chip ignores its low bit.
 * Only the first disabled part participates in serial enumeration. See
 * ares n64/rdram/{rdram,io}.cpp and n64brew RDRAM and MIPS Interface.
 */
static uint32_t *rdram_select(rl_n64 *m, uint32_t a)
{
    bool disabled = false;
    for (unsigned i = 0; i < m->rdram_size / RDRAM_CHIP_SIZE; ++i) {
        uint32_t *r = m->rdram_regs[i];
        if (!(r[3] & 0x02000000u)) {
            if (disabled)
                continue;
            disabled = true;
        }
        uint32_t v = r[1];
        uint32_t id = (v >> 26) | ((v >> 17) & 64u) | ((v >> 1) & 0x7f80u) | ((v << 8) & 0x8000u);
        if ((id & ~1u) == ((a >> 10) & 0x1feu))
            return r;
    }
    return NULL;
}

static bool rdram_registers_ready(const rl_n64 *m)
{
    return m->ri.loaded && (m->ri.regs[3] == 0x14u || m->ri.regs[3] == 0x28u);
}

static uint32_t rdram_read(rl_n64 *m, uint32_t a)
{
    if (!rdram_registers_ready(m) || (a & 0x80000u) || ((a & 4u) && !(m->mi.mode & 0x200u)))
        return 0;
    uint32_t *r = rdram_select(m, a);
    if (!r)
        return 0;
    if (a & 0x200u)
        return r[10];
    unsigned k = (a >> 2) & 15u;
    if (!(r[3] & 0x02000000u) || k >= 10)
        return 0;
    if (k == 2)
        return r[2] | 0x03030203u;
    if (k == 3)
        return r[3] ^ 0xc0c0c0c0u;
    if (k == 7)
        return RDRAM_MIN_INTERVAL;
    return r[k];
}

static void rdram_write(rl_n64 *m, uint32_t a, uint32_t v)
{
    unsigned repeat = (m->mi.mode & 0x80u) ? (m->mi.mode & 127u) + 1u : 0;
    m->mi.mode &= ~0x80u;
    if (!rdram_registers_ready(m))
        return;
    uint32_t *selected = rdram_select(m, a);
    unsigned k = (a >> 2) & 15u;
    for (unsigned i = 0; i < m->rdram_size / RDRAM_CHIP_SIZE; ++i) {
        uint32_t *r = m->rdram_regs[i];
        if (!(a & 0x80000u) && r != selected)
            continue;
        if (a & 0x200u) {
            r[10] = v;
            continue;
        }
        if (!k || k >= 9)
            continue;
        uint32_t data = v;
        if ((r[2] & 0x38u) != 8u) {
            if (repeat < 16)
                continue;
            data = (v << 16) | (v >> 16);
        }
        if (k == 1)
            r[k] = data & RDRAM_ID_MASK;
        else if (k == 2)
            r[k] = data & 0x38381838u;
        else if (k == 3)
            r[k] = data & RDRAM_MODE_MASK;
        else if (k == 5)
            r[k] = data & RDRAM_REFROW_MASK;
        else if (k != 7)
            r[k] = data;
    }
}

/** @brief RI_CURRENT_LOAD readback combines bits from adjacent latches (ares n64/ri/io.cpp). */
static uint32_t ri_read(const rl_n64 *m, unsigned k)
{
    const uint32_t *r = m->ri.regs;
    if (k == 2)
        return 6u | (r[6] & 1u) | (r[0] & 8u) | (r[3] & 16u);
    return r[k];
}

static uint32_t span_read(const rl_n64 *m, unsigned r)
{
    switch (r & 3u) {
    case 1:
        return m->dp.span_test;
    case 2:
        return m->dp.span_addr;
    case 3:
        return m->dp.span_test ? m->dp.span[m->dp.span_addr] : 0u;
    default:
        return 0u;
    }
}

static void span_write(rl_n64 *m, unsigned r, uint32_t v)
{
    switch (r & 3u) {
    case 1:
        m->dp.span_test = (v & 1u) != 0;
        break;
    case 2:
        m->dp.span_addr = (uint8_t)(v & 0x7Fu);
        break;
    case 3:
        if (m->dp.span_test) {
            static const uint32_t masks[] = {UINT32_MAX, UINT32_MAX, 0xFFu, 0u};
            m->dp.span[m->dp.span_addr] = v & masks[m->dp.span_addr & 3u];
        }
        break;
    default:
        break;
    }
}

/** @brief A word read at a word-aligned physical address outside RDRAM. */
static uint32_t read_word(rl_n64 *m, uint32_t a)
{
    if (a >= 0x03F00000u && a < 0x04000000u)
        /* coverage: n64/registers 0x03F00000 0x03F00004 0x03F00008 0x03F0000C 0x03F00010 0x03F00014 */
        /* coverage: n64/registers 0x03F00018 0x03F0001C 0x03F00020 0x03F00024 */
        return rdram_read(m, a);
    /* coverage: n64/registers 0x04002000 */
    if (a >= 0x04000000u && a < 0x04040000u)
        return ld32(m->spmem + (a & 0x1FFCu));
    unsigned r = (a >> 2) & 15u;
    switch (a >> 20) {
    case 0x040:
        return rl_n64_sp_read(m, a);
    case 0x041:
        return rl_n64_dp_read(m, r & 7u);
    case 0x042:
        return span_read(m, r);
    case 0x043:
        return mi_read(m, r);
    case 0x044:
        return rl_n64_vi_read(m, r);
    case 0x045:
        return rl_n64_ai_read(m, r & 7u);
    case 0x046:
        return rl_n64_pi_read(m, r);
    case 0x047:
        /* coverage: n64/registers 0x04700000 0x04700004 0x04700008 0x0470000C 0x04700010 0x04700014 */
        /* coverage: n64/registers 0x04700018 0x0470001C */
        return ri_read(m, r & 7u);
    case 0x048:
        return rl_n64_si_read(m, a);
    default:
        break;
    }
    if (rl_n64_si_mapped(a))
        return rl_n64_si_bus_read(m, a);
    if (a >= 0x05000000u)
        return rl_n64_cart_read(m, a);
    return 0;
}

static void write_word(rl_n64 *m, uint32_t a, uint32_t v)
{
    if (a >= 0x03F00000u && a < 0x04000000u) {
        /* coverage: n64/registers 0x03F80000 */
        rdram_write(m, a, v);
        return;
    }
    if (a >= 0x04000000u && a < 0x04040000u) {
        /* coverage: n64/registers 0x04000000 */
        st32(m->spmem + (a & 0x1FFCu), v);
        rl_n64_code_sp_written(m, a & 0x1FFCu, 4);
        if (a & 0x1000u)
            /* coverage: n64/registers 0x04001000 */
            rl_n64_imem_written(m, a & 0xFFCu, 4);
        return;
    }
    unsigned r = (a >> 2) & 15u;
    switch (a >> 20) {
    case 0x040:
        rl_n64_sp_write(m, a, v);
        return;
    case 0x041:
        rl_n64_dp_write(m, r & 7u, v);
        return;
    case 0x042:
        span_write(m, r, v);
        return;
    case 0x043:
        mi_write(m, r, v);
        return;
    case 0x044:
        rl_n64_vi_write(m, r, v);
        return;
    case 0x045:
        rl_n64_ai_write(m, r & 7u, v);
        return;
    case 0x046:
        rl_n64_pi_write(m, r, v);
        return;
    case 0x047:
        r &= 7u;
        if (r == 2)
            m->ri.loaded = true;
        if (r == 0)
            v &= 0xFu;
        m->ri.regs[r] = r == 6 ? 0 : r == 7 ? 0xff00u : v;
        return;
    case 0x048:
        rl_n64_si_write(m, a, v);
        return;
    default:
        break;
    }
    if (rl_n64_si_mapped(a))
        rl_n64_si_bus_write(m, a, v);
    else if (a >= 0x05000000u)
        rl_n64_cart_write(m, a, v);
}

/** @brief read_word without a side effect: false where the read has one (cartridge, PIF bus). */
static bool peek_word(rl_n64 *m, uint32_t a, uint32_t *out)
{
    unsigned r = (a >> 2) & 15u;
    if (a >= 0x03F00000u && a < 0x04000000u)
        *out = rdram_read(m, a);
    else if (a >= 0x04000000u && a < 0x04040000u)
        *out = ld32(m->spmem + (a & 0x1FFCu));
    else
        switch (a >> 20) {
        case 0x040:
            *out = rl_n64_sp_peek(m, a);
            break;
        case 0x041:
            *out = rl_n64_dp_peek(m, r & 7u);
            break;
        case 0x042:
            *out = span_read(m, r);
            break;
        case 0x043:
            *out = mi_read(m, r);
            break;
        case 0x044:
            *out = rl_n64_vi_peek(m, r);
            break;
        case 0x045:
            *out = rl_n64_ai_peek(m, r & 7u);
            break;
        case 0x046:
            *out = rl_n64_pi_read(m, r);
            break;
        case 0x047:
            *out = ri_read(m, r & 7u);
            break;
        case 0x048:
            *out = rl_n64_si_read(m, a);
            break;
        default:
            return false;
        }
    return true;
}

bool rl_n64_peek(rl_n64 *m, uint32_t paddr, uint32_t size, uint64_t *out)
{
    paddr &= 0x1FFFFFFFu;
    if (paddr < RDRAM_REGS_BASE) {
        uint64_t v = 0;
        for (uint32_t i = 0; i < size; i++)
            v = v << 8 | (paddr + i < m->rdram_size ? rl_n64_cpu_rd8(m, paddr + i) : 0u);
        *out = v;
        return true;
    }
    if (paddr >= 0x05000000u && !rl_n64_si_mapped(paddr)) {
        uint64_t v = 0;
        for (uint32_t i = 0; i < size; i++) {
            uint8_t b;
            if (!rl_n64_cart_peek(m, paddr + i, &b))
                return false;
            v = v << 8 | b;
        }
        *out = v;
        return true;
    }
    uint32_t hi = 0, lo = 0;
    if (!peek_word(m, paddr & ~3u, &lo))
        return false;
    if (size == 8) {
        if (!peek_word(m, paddr & ~7u, &hi) || !peek_word(m, (paddr & ~7u) + 4u, &lo))
            return false;
        *out = (uint64_t)hi << 32 | lo;
    } else if (size == 4) {
        *out = lo;
    } else {
        unsigned shift = (4u - size - (paddr & 3u)) * 8u;
        *out = (lo >> shift) & (size == 1 ? 0xFFu : 0xFFFFu);
    }
    return true;
}

static void probe_rdram(rl_n64 *m, uint32_t paddr, uint32_t size)
{
    uint32_t last = paddr + size - 1u;
    if (paddr < RL_N64_RDRAM_SIZE && last >= m->rdram_size && m->rdram_size < RL_N64_RDRAM_SIZE)
        m->ri.regs[6] |= RI_ACK;
    if (last >= RL_N64_RDRAM_SIZE)
        m->ri.regs[6] |= RI_OVER;
}

uint64_t rl_n64_read(rl_n64 *m, uint32_t paddr, uint32_t size)
{
    paddr &= 0x1FFFFFFFu;
    if (paddr < RDRAM_REGS_BASE) {
        probe_rdram(m, paddr, size);
        uint64_t v = 0;
        for (uint32_t i = 0; i < size; i++)
            v = v << 8 | (paddr + i < m->rdram_size ? rl_n64_cpu_rd8(m, paddr + i) : 0u);
        return v;
    }
    rl_n64_sp_catch_up(m, rl_n64_now(m));
    if (size == 8)
        return (uint64_t)read_word(m, paddr & ~7u) << 32 | read_word(m, (paddr & ~7u) + 4u);
    uint32_t w = read_word(m, paddr & ~3u);
    if (size == 4)
        return w;
    unsigned shift = (4u - size - (paddr & 3u)) * 8u;
    return (w >> shift) & (size == 1 ? 0xFFu : 0xFFFFu);
}

void rl_n64_write(rl_n64 *m, uint32_t paddr, uint32_t size, uint64_t value)
{
    paddr &= 0x1FFFFFFFu;
    if (paddr < RDRAM_REGS_BASE) {
        probe_rdram(m, paddr, size);
        for (uint32_t i = 0; i < size && paddr + i < m->rdram_size; i++)
            rl_n64_cpu_wr8(m, paddr + i, (uint8_t)(value >> (8u * (size - 1u - i))));
        return;
    }
    rl_n64_sp_catch_up(m, rl_n64_now(m));
    if (size == 8) {
        write_word(m, paddr & ~7u, (uint32_t)(value >> 32));
        write_word(m, (paddr & ~7u) + 4u, (uint32_t)value);
        return;
    }
    unsigned shift = size == 4 ? 0 : (4u - size - (paddr & 3u)) * 8u;
    write_word(m, paddr & ~3u, (uint32_t)value << shift);
}

bool rl_n64_repeat_armed(const rl_n64 *m) { return (m->mi.mode & 0x80u) != 0; }

static void repeat_pattern(rl_n64 *m, uint32_t paddr, uint64_t source, bool writeback)
{
    uint32_t end = (m->mi.mode & 0x7fu) + 1u;
    m->mi.mode &= ~0x80u;
    uint32_t page = paddr & ~0x7ffu;
    uint32_t beat = paddr & 0x7f8u;
    for (uint32_t i = paddr & 7u; i < end; ++i) {
        uint32_t target = page | ((beat + i) & 0x7ffu);
        uint8_t v = (uint8_t)(source >> (8u * (7u - (i & 7u))));
        if (writeback && (target & ~15u) != paddr)
            rl_n64_wr8(m, target, v);
        else
            rl_n64_cpu_wr8(m, target, v);
    }
}

bool rl_n64_repeat_write(rl_n64 *m, uint32_t paddr, uint32_t size, uint64_t source)
{
    if (!rl_n64_repeat_armed(m) || paddr >= m->rdram_size ||
        (size != 1 && size != 2 && size != 4 && size != 8) || (paddr & (size - 1u)))
        return false;
    if (size != 8) {
        unsigned shift = size < 4 ? 8u * (paddr & 3u) : 0;
        uint32_t lanes = (uint32_t)source << shift;
        source = (uint64_t)lanes << 32 | lanes;
    }
    repeat_pattern(m, paddr, source, false);
    return true;
}

bool rl_n64_is_pal(const rl_n64 *m) { return m->pal; }

uint32_t rl_n64_tv_type(const rl_n64 *m) { return m->mpal ? 2u : m->pal ? 0u : 1u; }

/** @brief What the PIF's boot leaves before the boot code runs: the ROM's first 4 KiB in DMEM, the PI domain 1 timing from the header and the RI registers. */
static void pif_state(rl_n64 *m)
{
    const uint8_t *boot = m->rom;
    size_t boot_len = m->rom_len;
    uint32_t source = 0;
    if (!boot_len && m->dd && m->dd->ipl) {
        boot = m->dd->ipl;
        boot_len = m->dd->ipl_len;
        source = RL_N64_SOURCE_IPL;
    }
    size_t head = boot_len < 0x1000u ? boot_len : 0x1000u;
    memcpy(m->spmem, boot, head);
    rl_n64_code_loaded(m, source, 0, 0x04000000u, (uint32_t)head);
    if (boot_len >= 4) {
        m->pi.bsd[0].latency = boot[3];
        m->pi.bsd[0].pulse_width = boot[2];
        m->pi.bsd[0].page_size = boot[1] & 0xFu;
        m->pi.bsd[0].release = (boot[1] >> 4) & 3u;
    }
    m->ri.loaded = true;
    m->ri.regs[0] = 0x0Eu;
    m->ri.regs[1] = 0x40u;
    m->ri.regs[3] = 0x14u;
    m->ri.regs[4] = 0x00063634u;
}

/* coverage: n64/modes pif.boot.hle */
bool rl_n64_pif_boot(rl_n64 *m)
{
    if (!m->code.sp_count)
        return false;
    pif_state(m);
    return true;
}

void rl_n64_boot(rl_n64 *m, const rl_n64_boot_info *b)
{
    pif_state(m);
    for (unsigned i = 0; i < m->rdram_size / RDRAM_CHIP_SIZE; ++i) {
        m->rdram_regs[i][1] = i << 27;
        m->rdram_regs[i][2] = 8;
        m->rdram_regs[i][3] = 0x02000000u;
    }
    uint32_t dram = b->entry & 0x1FFFFFFFu;
    uint32_t len = 0x100000u;
    if (m->rom_len < 0x1000u)
        len = 0;
    else if (m->rom_len - 0x1000u < len)
        len = (uint32_t)(m->rom_len - 0x1000u);
    if (dram + len > m->rdram_size)
        len = dram < m->rdram_size ? m->rdram_size - dram : 0;
    rl_n64_rdram_put(m, dram, m->rom + 0x1000u, len);
    rl_n64_code_loaded(m, 0, 0x1000u, dram, len);
    m->pi.dram = (dram + len) & 0xFFFFFEu;
    m->pi.cart = 0x10001000u + len;
    m->pi.wr_len = 0x7Fu;
    rl_n64_wr32(m, 0x300u, rl_n64_tv_type(m));
    rl_n64_wr32(m, 0x304u, 0);
    rl_n64_wr32(m, 0x308u, 0xB0000000u);
    rl_n64_wr32(m, 0x30Cu, 0);
    rl_n64_wr32(m, 0x314u, 0);
    rl_n64_wr32(m, (b->cic == 6105 ? 0x3F0u : 0x318u), m->rdram_size);
}

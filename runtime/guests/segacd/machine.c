/**
 * @file machine.c
 * @brief The Mega-CD machine: device wiring, the main side's expansion
 * hooks, the sub 68000 on the multi-CPU core, device catch-up from sub
 * clocks and the audio mixer. See machine.h.
 */
#include "machine.h"

#include "bus.h"
#include "sub_bus.h"

#include <stdlib.h>
#include <string.h>

#define SEGACD_SUB_CODE_BASE 0x6000u
#define SEGACD_PRG_BYTES (SEGACD_PRG_WORDS * 2u)

static uint32_t master_hz(const segacd_machine *m) { return m->cfg.master_hz ? m->cfg.master_hz : SEGACD_MASTER_NTSC; }

static uint64_t scale(uint64_t v, uint64_t mul, uint64_t div, bool up)
{
    uint64_t q = v / div, r = v % div;
    uint64_t p = r * mul;
    return q * mul + p / div + (up && p % div ? 1u : 0u);
}

static uint64_t gcd(uint64_t a, uint64_t b)
{
    while (b) {
        uint64_t t = a % b;
        a = b;
        b = t;
    }
    return a;
}

static void set_timeline(segacd_machine *m)
{
    uint64_t g = gcd(master_hz(m), SEGACD_SUB_HZ);
    m->ticks_per_master = SEGACD_SUB_HZ / g;
    m->sub_ratio = (uint32_t)(master_hz(m) / g);
    m->main_ratio = (uint32_t)(MD_M68K_DIV * m->ticks_per_master);
}

uint64_t segacd_machine_clock_of(const segacd_machine *m, uint64_t tick) { return tick / m->sub_ratio; }

uint64_t segacd_machine_tick_of_master(const segacd_machine *m, uint64_t master) { return master * m->ticks_per_master; }

static uint64_t tick_of(const segacd_machine *m, uint64_t clock) { return clock * m->sub_ratio; }

void segacd_machine_sched_config(const segacd_machine *m, rl_sched_config *cfg)
{
    *cfg = (rl_sched_config){.ordered = true, .slice = segacd_machine_tick_of_master(m, master_hz(m) / 1000u)};
}

static void mirror_prg(segacd_machine *m, uint32_t index)
{
    if (!m->sub_mem || index >= SEGACD_PRG_WORDS)
        return;
    uint16_t w = m->gate.prg[index];
    uint32_t off = index * 2u;
    m->sub_mem[off] = (uint8_t)(w >> 8);
    m->sub_mem[off + 1u] = (uint8_t)w;
    if (m->sub_code_mem)
        rl_rc_store(m->sub_code_mem, 0, off);
}

static int sub_code_place(void *opaque, uint64_t addr, uint16_t *src, uint64_t *off)
{
    (void)opaque;
    if (addr >= SEGACD_PRG_BYTES)
        return 0;
    *src = 0;
    *off = addr;
    return 1;
}

static int sub_code_byte(void *opaque, uint16_t src, uint64_t off)
{
    const segacd_machine *m = opaque;
    return src == 0 && off < SEGACD_PRG_BYTES ? m->sub_mem[off] : -1;
}

static uint16_t memory_mode(const segacd_gate *g) { return (uint16_t)(g->word_mode << 2 | (g->word_priority & 3u) << 3); }

static void sync_modes(segacd_machine *m)
{
    segacd_asic_set_memory_mode(&m->asic, memory_mode(&m->gate));
    m->cdc.wram_1m = m->gate.word_mode;
    m->cdc.irq.enable = m->gate.irq_enable[SEGACD_IRQ_CDC];
    m->cdd.irq.enable = m->gate.irq_enable[SEGACD_IRQ_CDD];
}

static void poll_lines(segacd_machine *m)
{
    sync_modes(m);
    segacd_cdc_poll(&m->cdc);
    bool c5 = m->cdc.irq.pending;
    if (c5 && !m->cdc_line)
        segacd_gate_raise_sub_irq(&m->gate, SEGACD_IRQ_CDC);
    m->cdc_line = c5;
    bool c4 = m->cdd.irq.pending;
    if (c4 && !m->cdd_line)
        segacd_gate_raise_sub_irq(&m->gate, SEGACD_IRQ_CDD);
    m->cdd_line = c4;
    if (m->cdd.subcode_pending) {
        m->cdd.subcode_pending = false;
        segacd_gate_raise_sub_irq(&m->gate, SEGACD_IRQ_SUBCODE);
    }
}

static void advance(segacd_machine *m, uint64_t clocks)
{
    while (clocks) {
        uint32_t n = 384u - m->divider;
        if (n > clocks)
            n = (uint32_t)clocks;
        m->clock += n;
        m->divider += n;
        clocks -= n;
        segacd_pcm_catch_up(&m->pcm, m->clock);
        segacd_cdd_step(&m->cdd, n);
        segacd_cdc_step(&m->cdc, n);
        segacd_asic_run(&m->asic, n);
        if (m->divider >= 384u) {
            m->divider = 0;
            segacd_gate_clock(&m->gate);
        }
        poll_lines(m);
    }
}

void segacd_machine_catch_up(segacd_machine *m, uint64_t tick)
{
    if (tick <= m->tick)
        return;
    m->tick = tick;
    uint64_t to = segacd_machine_clock_of(m, tick);
    if (to > m->clock)
        advance(m, to - m->clock);
}

static bool sub_held(const segacd_machine *m) { return segacd_gate_sub_halted(&m->gate); }

static void post_event(segacd_machine *m)
{
    if (!m->sched || sub_held(m))
        return;
    uint64_t n;
    const segacd_gate *g = &m->gate;
    if (g->timer_frequency || m->asic.active || m->cdc.transfer.active)
        n = 384u - m->divider;
    else
        n = (uint64_t)(SEGACD_CDD_COUNTER - 1u - m->cdd.counter) * SEGACD_CDD_DIVIDER +
            (SEGACD_CDD_DIVIDER - m->cdd.divider % SEGACD_CDD_DIVIDER);
    if (n == 0)
        n = 1;
    uint64_t when = tick_of(m, m->clock + n);
    if (when <= m->tick)
        when = m->tick + 1u;
    rl_sched_post(m->sched, &m->event, when);
}

static void event_fire(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s;
    segacd_machine *m = e->opaque;
    segacd_machine_catch_up(m, when);
    post_event(m);
}

static void set_sub_ipl(void *user, unsigned level)
{
    segacd_machine *m = user;
    if (!m->sub_thread)
        return;
    rl_ctx *c = m->sub_thread->ctx;
    c->irq_level = (uint8_t)level;
    c->irq_vector = RL_M68K_AUTOVECTOR;
    if (!m->sched)
        return;
    for (unsigned n = 1; n <= 6u; n++)
        if (n != level)
            rl_sched_lower(m->sched, SEGACD_SUB_LINE(n));
    if (level)
        rl_sched_raise(m->sched, SEGACD_SUB_LINE(level));
}

static void main_irq2(void *user)
{
    segacd_machine *m = user;
    if (m->cfg.main_irq2)
        m->cfg.main_irq2(m->cfg.user);
}

static void sub_reset(void *user)
{
    segacd_machine *m = user;
    m->sub_poll = (segacd_poll_tail){0};
    m->sub_reset_pending = true;
    if (m->sub_cpu)
        rl_sched_break(m->sub_cpu);
}

static void peripheral_reset(void *user)
{
    segacd_machine *m = user;
    m->sub_poll = (segacd_poll_tail){0};
    segacd_cdc_reset(&m->cdc);
    segacd_disc_ops disc = m->cdd.disc;
    bool loaded = m->cdd.loaded;
    segacd_cdd_reset(&m->cdd, loaded ? &disc : NULL);
    m->cdc_line = m->cdd_line = false;
}

static uint16_t cdc_read(void *user, uint32_t address, bool upper, bool lower, uint16_t data)
{
    (void)upper;
    (void)lower;
    segacd_machine *m = user;
    if (address == 0xA12004u)
        return segacd_cdc_main_ctrl(&m->cdc);
    if (address == 0xA12008u && m->cdc.transfer.destination != SEGACD_CDC_DEST_MAIN)
        return data;
    if (address == 0xFF8008u && m->cdc.transfer.destination != SEGACD_CDC_DEST_SUB)
        return data;
    uint16_t v = segacd_cdc_io_read(&m->cdc, address & 0x1FFu);
    poll_lines(m);
    return v;
}

static void cdc_write(void *user, uint32_t address, bool upper, bool lower, uint16_t data)
{
    segacd_machine *m = user;
    segacd_cdc_io_write(&m->cdc, address & 0x1FFu, data, upper, lower);
    poll_lines(m);
}

static uint16_t cdd_read(void *user, uint32_t address, bool upper, bool lower, uint16_t data)
{
    (void)upper;
    (void)lower;
    (void)data;
    segacd_machine *m = user;
    return segacd_cdd_io_read(&m->cdd, address & 0x1FFu);
}

static void cdd_write(void *user, uint32_t address, bool upper, bool lower, uint16_t data)
{
    segacd_machine *m = user;
    segacd_cdd_io_write(&m->cdd, address & 0x1FFu, data, upper, lower);
    segacd_cdd_trace *trace = m->cfg.cdd_trace;
    if (trace && trace->active && lower && (address & 0x1FEu) == 0x04Au) {
        const uint8_t *command = m->cdd.command;
        trace->flags[trace->active - 1u][1] = command[0] == SEGACD_CDD_CMD_REQUEST &&
            command[3] == SEGACD_CDD_REQ_ABSOLUTE && segacd_cdd_checksum_ok(command);
    }
    poll_lines(m);
}

static uint16_t asic_read(void *user, uint32_t address, bool upper, bool lower, uint16_t data)
{
    (void)upper;
    (void)lower;
    (void)data;
    segacd_machine *m = user;
    return segacd_asic_read_reg(&m->asic, address & 0xFFu);
}

static void asic_write(void *user, uint32_t address, bool upper, bool lower, uint16_t data)
{
    segacd_machine *m = user;
    uint32_t reg = address & 0xFFu;
    unsigned lanes = (upper ? SEGACD_ASIC_UPPER : 0u) | (lower ? SEGACD_ASIC_LOWER : 0u);
    segacd_asic_write_reg(&m->asic, reg, data, lanes);
    if (m->sched)
        post_event(m);
}

static void asic_irq(segacd_asic *asic, void *user)
{
    (void)asic;
    segacd_machine *m = user;
    segacd_gate_raise_sub_irq(&m->gate, SEGACD_IRQ_ASIC);
}

static uint16_t pcm_read(void *user, uint32_t address, uint16_t data)
{
    segacd_machine *m = user;
    return (uint16_t)((data & 0xFF00u) | segacd_pcm_read(&m->pcm, address << 1 | 1u));
}

static void pcm_write(void *user, uint32_t address, uint8_t data)
{
    segacd_machine *m = user;
    segacd_pcm_write(&m->pcm, address << 1 | 1u, data);
}

static void dma_pcm(void *user, uint16_t addr, uint8_t value)
{
    segacd_machine *m = user;
    segacd_pcm_write(&m->pcm, (uint32_t)addr << 1 | 1u, value);
}

static void trace_prg(segacd_machine *m, uint32_t addr, bool upper, bool lower, uint8_t source)
{
    uint8_t *map = m->cfg.prg_trace;
    if (!map || !m->sub_released || addr >= SEGACD_PRG_TRACE_BYTES)
        return;
    if (upper)
        map[addr] |= source;
    if (lower)
        map[addr + 1u] |= source;
}

static void cpu_prg_written(void *user, uint32_t addr, bool upper, bool lower, bool sub)
{
    trace_prg(user, addr, upper, lower, sub ? 2u : 1u);
}

static void dma_prg(void *user, uint32_t addr, uint16_t value)
{
    segacd_machine *m = user;
    uint32_t i = (addr & 0x7FFFFu) >> 1;
    m->gate.prg[i] = value;
    trace_prg(m, i * 2u, true, true, 4u);
    mirror_prg(m, i);
}

static void dma_wram(void *user, uint32_t addr, uint16_t value)
{
    segacd_machine *m = user;
    (void)segacd_gate_sub_write(&m->gate, addr, true, true, value);
}

int segacd_machine_init(segacd_machine *m, const segacd_machine_config *cfg)
{
    memset(m, 0, sizeof *m);
    if (cfg)
        m->cfg = *cfg;
    uint32_t end = m->cfg.sub_code_end;
    if ((m->cfg.sub_code != NULL) != (end != 0) || (end && (end <= SEGACD_SUB_CODE_BASE || end > SEGACD_PRG_BYTES)))
        return -1;
    if (m->cfg.later_end && (!end || m->cfg.later_base < end ||
                              m->cfg.later_base >= m->cfg.later_end || m->cfg.later_end > SEGACD_PRG_BYTES))
        return -1;
    m->sub_mem = calloc(1, (size_t)SEGACD_SUB_SPACE_SIZE);
    if (!m->sub_mem)
        return -1;
    segacd_gate_ops ops = {
        .user = m,
        .set_sub_ipl = set_sub_ipl,
        .main_irq2 = main_irq2,
        .sub_reset = sub_reset,
        .prg_written = m->cfg.prg_trace ? cpu_prg_written : NULL,
        .peripheral_reset = peripheral_reset,
        .cdc_read = cdc_read,
        .cdc_write = cdc_write,
        .cdd_read = cdd_read,
        .cdd_write = cdd_write,
        .asic_read = asic_read,
        .asic_write = asic_write,
        .pcm_read = pcm_read,
        .pcm_write = pcm_write,
    };
    set_timeline(m);
    segacd_gate_init(&m->gate, &ops);
    segacd_asic_init(&m->asic, m->gate.word, asic_irq, m);
    m->cdc.bus = (segacd_cdc_bus){.user = m, .pcm_write = dma_pcm, .prg_write = dma_prg, .wram_write = dma_wram};
    m->cdd.cdc = &m->cdc;
    m->cdd.dac = &m->cdda;
    m->ints.opaque = m;
    segacd_machine_power(m, false);
    if (m->cfg.sub_code) {
        const uint64_t size = SEGACD_PRG_BYTES;
        m->sub_code_view = (rl_rc_view){.opaque = m, .place = sub_code_place, .byte = sub_code_byte};
        m->sub_code_mem = rl_rc_mem_new(&size, 1);
        if (m->sub_code_mem)
            m->sub_code_cpu = rl_rc_cpu_new(m->sub_code_mem, m->cfg.sub_code, &m->sub_code_view);
        if (!m->sub_code_cpu) {
            segacd_machine_free(m);
            return -1;
        }
    }
    return 0;
}

void segacd_machine_free(segacd_machine *m)
{
    if (m->sub_thread)
        rl_thread_free(m->sub_thread);
    rl_cpu_table_free(&m->sub_table);
    rl_rc_cpu_free(m->sub_code_cpu);
    rl_rc_mem_free(m->sub_code_mem);
    free(m->sub_mem);
    m->sub_thread = NULL;
    m->sub_code_cpu = NULL;
    m->sub_code_mem = NULL;
    m->sub_mem = NULL;
}

void segacd_machine_power(segacd_machine *m, bool reset)
{
    m->main_activity = m->sub_activity = 0;
    m->main_poll.matches = 0;
    m->sub_poll = (segacd_poll_tail){0};
    segacd_gate_power(&m->gate, reset);
    segacd_asic_init(&m->asic, m->gate.word, asic_irq, m);
    segacd_pcm_reset(&m->pcm);
    segacd_cdc_reset(&m->cdc);
    segacd_cdda_reset(&m->cdda);
    segacd_cdd_reset(&m->cdd, m->disc.toc ? &m->disc : NULL);
    m->clock = segacd_machine_clock_of(m, m->tick);
    m->divider = 0;
    m->cdc_line = m->cdd_line = false;
    m->mix_frames = 0;
    m->mix_pcm = 0;
    m->mix_hold = (segacd_pcm_sample){0, 0};
    for (uint32_t i = 0; i < SEGACD_PRG_WORDS; i++)
        mirror_prg(m, i);
    sync_modes(m);
}

void segacd_machine_set_bios(segacd_machine *m, const uint8_t *bios, size_t size) { segacd_gate_set_bios(&m->gate, bios, size); }

void segacd_machine_insert_disc(segacd_machine *m, const segacd_disc_ops *disc)
{
    if (!disc) {
        memset(&m->disc, 0, sizeof m->disc);
        segacd_cdd_eject(&m->cdd);
        return;
    }
    m->disc = *disc;
    segacd_cdd_insert(&m->cdd, &m->disc);
}

static uint8_t activity(uint32_t address, uint32_t flag, bool write)
{
    uint8_t access = write ? 2u : 1u;
    return (address & 0xFFFFFEu) == flag ? (uint8_t)(access | (access << 2)) : access;
}

static void poll_read(segacd_poll_tail *tail, uint32_t address, bool upper, bool lower, uint16_t value)
{
    address &= 0xFFFFFEu;
    value &= (uint16_t)((upper ? 0xFF00u : 0u) | (lower ? 0xFFu : 0u));
    uint8_t lanes = (uint8_t)((upper ? 2u : 0u) | (lower ? 1u : 0u));
    if (tail->address != address || tail->lanes != lanes || tail->value != value)
        *tail = (segacd_poll_tail){.address = address, .value = value, .lanes = lanes, .matches = 1};
    else if (tail->matches != UINT8_MAX)
        tail->matches++;
}

static uint16_t poll_word(const uint8_t *image, uint32_t at)
{
    return (uint16_t)((uint16_t)image[at] << 8 | image[at + 1]);
}

static bool poll_branch(unsigned cond, bool n, bool z, bool v, bool c)
{
    switch (cond) {
    case 2: return !c && !z;
    case 3: return c || z;
    case 4: return !c;
    case 5: return c;
    case 6: return !z;
    case 7: return z;
    case 8: return !v;
    case 9: return v;
    case 10: return !n;
    case 11: return n;
    case 12: return n == v;
    case 13: return n != v;
    case 14: return !z && n == v;
    case 15: return z || n != v;
    default: return false;
    }
}

static bool poll_address(const uint8_t *image, uint32_t size, uint32_t *pos, unsigned ea,
                         const rl_ctx *ctx, uint32_t *address)
{
    if ((ea & 0x38u) == 0x10u && ctx) {
        const uint32_t reg[] = {ctx->a0, ctx->a1, ctx->a2, ctx->a3, ctx->a4, ctx->a5, ctx->a6,
                                ctx->sr & 0x2000u ? ctx->isp : ctx->usp};
        *address = reg[ea & 7u];
        return true;
    }
    if (ea == 0x38u && size - *pos >= 2) {
        *address = (uint32_t)(int32_t)(int16_t)poll_word(image, *pos);
        *pos += 2;
        return true;
    }
    if (ea == 0x39u && size - *pos >= 4) {
        *address = (uint32_t)poll_word(image, *pos) << 16 | poll_word(image, *pos + 2u);
        *pos += 4;
        return true;
    }
    return false;
}

static uint8_t poll_loop(const uint8_t *image, uint32_t size, uint64_t pc, const segacd_poll_tail *tail,
                         const rl_ctx *ctx)
{
    if (!image || size < 6 || pc > size - 2u || (pc & 1u))
        return 12;
    uint8_t reason = 12;
    for (uint32_t d = 0; d <= 12 && d <= pc; d += 2) {
        uint32_t at = (uint32_t)pc - d, pos = at + 2u;
        uint16_t op = poll_word(image, at);
        unsigned width, extra = 0;
        bool bit = (op & 0xFFC0u) == 0x0800u;
        bool cmp = (op & 0xFF00u) == 0x0C00u;
        if (bit || cmp || (op & 0xFF00u) == 0x4A00u)
            width = bit ? 0 : (op >> 6) & 3u;
        else if ((op & 0xF1C0u) == 0x1000u || (op & 0xF1C0u) == 0x3000u)
            width = op >> 12 == 3;
        else
            continue;
        if (width > 1 || (op & 0x3Fu) < 0x10u)
            continue;
        if (bit || cmp) {
            if (size - pos < 2)
                continue;
            extra = poll_word(image, pos);
            pos += 2;
        }
        uint32_t address;
        unsigned ea = op & 0x3Fu;
        if (!poll_address(image, size, &pos, ea, ctx, &address)) {
            if (at == pc) {
                reason = 10;
            } else if ((ea & 0x38u) == 0x28u && size - pos >= 4 && ctx && pc == pos + 2u &&
                       poll_address(image, size, &pos, 0x10u | (ea & 7u), ctx, &address)) {
                address += (uint32_t)(int32_t)(int16_t)poll_word(image, pos);
                uint16_t branch = poll_word(image, pos + 2u);
                if ((address & 0xFFFFFEu) == tail->address &&
                    (width ? 3 : (address & 1u) ? 1 : 2) == tail->lanes &&
                    (branch & 0xF000u) == 0x6000u && (branch & 0x0F00u) >= 0x0200u &&
                    (int8_t)(branch & 0xFFu) == -(int32_t)(pos + 4u - at))
                    reason = 10;
            }
            continue;
        }
        if ((address & 0xFFFFFEu) != tail->address || (width ? 3 : (address & 1u) ? 1 : 2) != tail->lanes)
            continue;
        bool at_boundary = pc == at || pc == pos;
        bool write_in_shape = false;
        for (unsigned i = 0; i < 2 && size - pos >= 2; i++) {
            uint16_t middle = poll_word(image, pos);
            if (middle == 0x4E71u) {
                pos += 2;
            } else if (!write_in_shape && tail->wrote && (middle & 0xFFC0u) == 0x13C0u &&
                       (middle & 0x38u) == 0 && size - pos >= 6) {
                write_in_shape = true;
                pos += 6;
            } else {
                break;
            }
            at_boundary |= pc == pos;
        }
        if (!at_boundary || size - pos < 2)
            continue;
        uint16_t branch = poll_word(image, pos);
        if ((branch & 0xF000u) != 0x6000u)
            continue;
        int32_t displacement = (int8_t)(branch & 0xFFu);
        if (displacement == 0 && size - pos >= 4)
            displacement = (int16_t)poll_word(image, pos + 2u);
        if (displacement != -(int32_t)(pos + 2u - at))
            continue;
        unsigned cond = (branch >> 8) & 15u;
        if (write_in_shape && cond >= 2)
            return 11;
        if (tail->matches < 32)
            continue;
        unsigned value = width || tail->lanes == 1 ? tail->value : tail->value >> 8;
        if (bit) {
            if ((cond == 6 || cond == 7) && poll_branch(cond, false, !(value & (1u << (extra & 7u))), false, false))
                return 0;
        } else {
            unsigned sign = width ? 0x8000u : 0x80u;
            unsigned rhs = cmp ? extra & ((sign << 1) - 1u) : 0;
            unsigned result = (value - rhs) & ((sign << 1) - 1u);
            bool overflow = ((value ^ rhs) & (value ^ result) & sign) != 0;
            if (poll_branch(cond, (result & sign) != 0, result == 0, overflow, value < rhs))
                return 0;
        }
    }
    return reason;
}

uint8_t segacd_machine_poll_label(const segacd_machine *m, bool sub, const uint8_t *cart, uint32_t size,
                                  const rl_ctx *main_ctx)
{
    const segacd_poll_tail *tail = sub ? &m->sub_poll : &m->main_poll;
    const rl_sched_cpu *cpu = sub ? m->sub_cpu : m->main_cpu;
    const rl_ctx *ctx = sub ? (m->sub_thread ? m->sub_thread->ctx : NULL) : main_ctx;
    uint64_t pc;
    if (!m->cfg.prg_trace || !cpu)
        return 0;
    if (tail->matches < 32 && !tail->wrote)
        return 9;
    if (!rl_sched_sync_pc(cpu, &pc))
        return tail->matches < 32 ? 9 : 12;
    uint8_t reason = poll_loop(sub ? m->sub_mem : cart, sub ? SEGACD_PRG_BYTES : size, pc, tail, ctx);
    if (tail->matches < 32)
        return reason == 11 ? reason : 9;
    if (reason)
        return reason;
    uint32_t addr = tail->address;
    if (addr == (sub ? 0xFF800Eu : 0xA1200Eu))
        return tail->lanes == 2 ? 1 : tail->lanes == 1 ? 2 : 3;
    uint32_t base = sub ? 0xFF8000u : 0xA12000u;
    if (addr >= base + 4u && addr <= base + 10u && (sub || addr == base + 4u || addr == base + 8u))
        return 4;
    if (sub && addr >= 0xFF8034u && addr <= 0xFF804Au)
        return 5;
    if (addr == base + 12u || (sub && addr == 0xFF8030u))
        return 6;
    if ((sub && addr < SEGACD_PRG_BYTES) || (!sub && addr >= 0x420000u && addr < 0x440000u))
        return 7;
    return 8;
}

uint16_t segacd_machine_sub_read(segacd_machine *m, uint32_t addr, bool upper, bool lower)
{
    uint16_t v = segacd_gate_sub_read(&m->gate, addr & 0xFFFFFEu, upper, lower, m->sub_open);
    m->sub_open = v;
    if (m->cfg.prg_trace) {
        if ((addr & 0xFFFFFFu) < 8u && (m->sub_activity == 0 || m->sub_activity == 17u))
            m->sub_activity = 17u;
        else
            m->sub_activity = (uint8_t)((m->sub_activity & 15u) | activity(addr, 0xFF800Eu, false));
        poll_read(&m->sub_poll, addr, upper, lower, v);
    }
    poll_lines(m);
    return v;
}

bool segacd_machine_sub_write(segacd_machine *m, uint32_t addr, bool upper, bool lower, uint16_t data)
{
    if (m->cfg.prg_trace) {
        m->sub_activity = (uint8_t)((m->sub_activity & 15u) | activity(addr, 0xFF800Eu, true));
        m->sub_poll.matches = 0;
        m->sub_poll.wrote = true;
    }
    addr &= 0xFFFFFEu;
    if (!segacd_gate_sub_write(&m->gate, addr, upper, lower, data))
        return false;
    m->sub_open = data;
    if (addr <= 0x07FFFFu)
        mirror_prg(m, addr >> 1);
    poll_lines(m);
    if (m->sched && addr >= 0xFF8000u)
        post_event(m);
    return true;
}

static bool wram_blocked(const segacd_gate *g, uint32_t addr)
{
    return addr >= 0x080000u && addr <= 0x0BFFFFu && !g->word_mode && !g->word_switch;
}

static bool sub_shared(uint32_t addr)
{
    return (addr >= 0x080000u && addr <= 0x0DFFFFu) || (addr >= 0xFF8002u && addr <= 0xFF800Bu) ||
           (addr >= 0xFF800Eu && addr <= 0xFF802Fu);
}

static uint64_t dev_read(rl_device *d, uint64_t addr, uint32_t size, uint64_t now)
{
    (void)now;
    segacd_machine *m = d->opaque;
    uint32_t a = (uint32_t)(addr - SEGACD_SUB_SPACE) & 0xFFFFFFu;
    if (size == 1) {
        uint16_t w = segacd_machine_sub_read(m, a, !(a & 1u), a & 1u);
        return a & 1u ? (w & 0xFFu) : (uint64_t)(w >> 8);
    }
    uint64_t v = 0;
    for (uint32_t i = 0; i < size; i += 2u) {
        uint16_t w = segacd_machine_sub_read(m, (a + i) & 0xFFFFFFu, true, true);
        v |= (uint64_t)(w >> 8) << (8u * i) | (uint64_t)(w & 0xFFu) << (8u * (i + 1u));
    }
    return v;
}

static void dev_write(rl_device *d, uint64_t addr, uint32_t size, uint64_t value, uint64_t now)
{
    (void)now;
    segacd_machine *m = d->opaque;
    uint32_t a = (uint32_t)(addr - SEGACD_SUB_SPACE) & 0xFFFFFFu;
    if (size == 1) {
        uint16_t b = (uint16_t)(value & 0xFFu);
        (void)segacd_machine_sub_write(m, a, !(a & 1u), a & 1u, (uint16_t)(b << 8 | b));
        return;
    }
    for (uint32_t i = 0; i < size; i += 2u) {
        uint16_t w = (uint16_t)(((value >> (8u * i)) & 0xFFu) << 8 | ((value >> (8u * (i + 1u))) & 0xFFu));
        (void)segacd_machine_sub_write(m, (a + i) & 0xFFFFFFu, true, true, w);
    }
}

static void dev_catch_up(rl_device *d, uint64_t from, uint64_t to)
{
    (void)from;
    segacd_machine_catch_up(d->opaque, to);
}

static segacd_machine *machine_of(const rl_ctx *c) { return c->ints ? c->ints->opaque : NULL; }

int segacd_sub_code_guard(rl_ctx *c, uint64_t pc, uint64_t end, const rl_unit *unit, rl_fn *next)
{
    segacd_machine *m = machine_of(c);
    if (!m || (end <= SEGACD_SUB_CODE_BASE && !m->cfg.mode1_guard))
        return RL_OK;
    if (m->cfg.mode1_guard && pc >= SEGACD_PRG_BYTES)
        return RL_OK;
    rl_fn match = rl_rc_find_exact(m->sub_code_cpu, pc, 0);
    if (match) {
        if (rl_rc_last(m->sub_code_cpu)->unit != unit)
            *next = match;
        return RL_OK;
    }
    if (m->cfg.mode1_guard) {
        rl_miss_info miss = {pc, RL_SITE_NONE, RL_MISS_JUMP, 0};
        const char *reason = pc >= 0x5ee0u && pc < SEGACD_SUB_CODE_BASE
            ? "Sub call table changed" : "Sub Mode 1 code changed";
        return rl_pend_exit_process(c, rl_stop_code_miss(c, "missed code", &miss, "%s", reason));
    }
    if (pc >= m->cfg.later_base && pc < m->cfg.later_end) {
        rl_miss_info miss = {pc, RL_SITE_NONE, RL_MISS_JUMP, 0};
        return rl_pend_exit_process(c, rl_stop_code_miss(c, "missed code", &miss,
                                                        "later disc SP bytes do not match at 0x%llx",
                                                        (unsigned long long)pc));
    }
    if (pc >= m->cfg.sub_code_end)
        return RL_OK;
    static const char *const names[] = {"disc SP"};
    return rl_rc_missed(m->sub_code_cpu, c, pc, 0, names, 1);
}

static rl_sched_cpu *clock_of(const rl_ctx *c)
{
    struct rl_thread *t = rl_common((rl_ctx *)c)->thread;
    return t ? t->clock : NULL;
}

uint64_t segacd_sub_read(rl_ctx *c, uint8_t *mem, uint64_t addr, uint32_t size)
{
    (void)mem;
    rl_sched_cpu *k = clock_of(c);
    if (!k)
        return 0;
    uint32_t a = (uint32_t)addr & 0xFFFFFFu;
    if (sub_shared(a))
        rl_sched_order(k);
    return rl_sched_read(k, SEGACD_SUB_SPACE + a, size);
}

void segacd_sub_write(rl_ctx *c, uint8_t *mem, uint64_t addr, uint32_t size, uint64_t value)
{
    (void)mem;
    rl_sched_cpu *k = clock_of(c);
    segacd_machine *m = machine_of(c);
    if (!k || !m)
        return;
    uint32_t a = (uint32_t)addr & 0xFFFFFFu;
    if (sub_shared(a))
        rl_sched_order(k);
    for (uint32_t spins = 0; wram_blocked(&m->gate, a); spins++) {
        if (spins >= (1u << 20))
            return;
        rl_sched_stall(k, 4);
        rl_sched_order(k);
        rl_sched_sync(m->sched, rl_device_bit(&m->dev), rl_sched_now(k));
    }
    rl_sched_write(k, SEGACD_SUB_SPACE + a, size, value);
}

static uint64_t sub_lines(uint8_t ipl)
{
    uint64_t mask = 0;
    for (uint32_t n = (uint32_t)ipl + 1u; n <= 6u; n++)
        mask |= 1ull << SEGACD_SUB_LINE(n);
    return mask;
}

static int wait_released(segacd_machine *m)
{
    rl_sched_cpu *k = m->sub_cpu;
    if (!sub_held(m))
        return 0;
    if (rl_event_queued(&m->event))
        rl_sched_cancel(m->sched, &m->event);
    rl_sched_lower(m->sched, SEGACD_SUB_RUN_LINE);
    rl_sched_set_mask(k, 1ull << SEGACD_SUB_RUN_LINE);
    while (sub_held(m)) {
        if (!rl_sched_halt(k))
            return -1;
        rl_sched_lower(m->sched, SEGACD_SUB_RUN_LINE);
    }
    uint64_t cy = rl_sched_cycles_to_inline(k, m->release_tick);
    if (cy)
        rl_sched_stall(k, cy);
    rl_sched_set_mask(k, sub_lines(m->sub_thread->ctx->ipl));
    post_event(m);
    return 0;
}

static uint64_t redirect(rl_ctx *c, uint64_t pc)
{
    rl_pending *p = &rl_common(c)->pend;
    p->kind = RL_PEND_REDIRECT;
    p->pc = pc;
    p->sp = RL_SP_NONE;
    p->code = 0;
    return RL_IRQ_REDIRECT;
}

static uint64_t sub_irq_enter(rl_ctx *c, uint8_t *mem, uint64_t next)
{
    (void)mem;
    segacd_machine *m = machine_of(c);
    rl_sched_cpu *k = m->sub_cpu;
    rl_sched_order(k);
    if (wait_released(m) != 0) {
        m->sub_done = true;
        rl_pending *p = &rl_common(c)->pend;
        p->kind = RL_PEND_EXIT_THREAD;
        p->sp = RL_SP_NONE;
        return RL_IRQ_REDIRECT;
    }
    if (m->sub_reset_pending) {
        m->sub_reset_pending = false;
        return redirect(c, rl_m68k_entry(c->variant, 0));
    }
    uint32_t level = c->irq_level;
    if (level <= c->ipl) {
        rl_sched_set_mask(k, sub_lines(c->ipl));
        return RL_NO_IRQ;
    }
    rl_sched_sync(m->sched, rl_device_bit(&m->dev), rl_sched_now(k));
    m->sub_poll = (segacd_poll_tail){0};
    segacd_gate_lower_sub_irq(&m->gate, level);
    if (level == SEGACD_IRQ_CDD) {
        segacd_cdd_trace *trace = m->cfg.cdd_trace;
        if (trace && trace->active)
            trace->flags[trace->active - 1u][2] = 1;
        m->cdd.irq.pending = false;
        m->cdd_line = false;
    }
    c->ret = (uint32_t)next;
    c->level = (uint8_t)level;
    c->pstate = 0;
    rl_sched_set_mask(k, sub_lines((uint8_t)level));
    return rl_m68k_entry(c->variant, RL_M68K_AUTOVECTOR_BASE + level);
}

static uint64_t sub_irq_return(rl_ctx *c, uint8_t *mem, uint64_t expected)
{
    (void)mem;
    (void)expected;
    segacd_machine *m = machine_of(c);
    rl_sched_set_mask(m->sub_cpu, sub_lines(c->ipl));
    uint32_t a = (c->isp - 4u) & 0xFFFFFEu;
    uint32_t hi = segacd_gate_sub_read(&m->gate, a, true, true, 0);
    uint32_t lo = segacd_gate_sub_read(&m->gate, (a + 2u) & 0xFFFFFEu, true, true, 0);
    return (hi << 16 | lo) & 0xFFFFFFu;
}

static uint32_t sub_ack(void *opaque, uint32_t level)
{
    (void)opaque;
    (void)level;
    return RL_M68K_AUTOVECTOR;
}

static void sub_reset_line(void *opaque)
{
    segacd_machine *m = opaque;
    peripheral_reset(m);
}

static uint8_t sub_tas(void *opaque, uint32_t addr)
{
    segacd_machine *m = opaque;
    uint16_t w = segacd_machine_sub_read(m, addr, !(addr & 1u), addr & 1u);
    uint8_t v = (uint8_t)(addr & 1u ? w : w >> 8);
    uint8_t s = (uint8_t)(v | 0x80u);
    (void)segacd_machine_sub_write(m, addr, !(addr & 1u), addr & 1u, (uint16_t)(s << 8 | s));
    return v;
}

int segacd_machine_add_sub(void) { return rl_core_add_cpu(rl_m68k_cpu()); }

static const char *sub_miss_reason(void *opaque, uint64_t target)
{
    const segacd_machine *m = opaque;
    return m->cfg.mode1_guard && target >= 0x5ee0u && target < SEGACD_SUB_CODE_BASE
        ? "Sub call table unresolved" : NULL;
}

int segacd_machine_attach(segacd_machine *m, rl_sched *s, rl_sched_cpu *main_cpu, uint32_t id,
                          const rl_unit *const *units, uint32_t count)
{
    if (!s || m->sub_thread)
        return -1;
    if (rl_cpu_table_build(id, units, count, &m->sub_table) != 0)
        return -1;
    m->sub_thread = rl_thread_alloc_cpu(id);
    if (!m->sub_thread)
        return -1;
    m->sub_id = id;
    rl_dispatch_own(m->sub_thread->ctx, m->sub_table.table, m->sub_table.lo, m->sub_table.count);
    m->sub_cpu = rl_sched_add_cpu(s, m->sub_ratio);
    if (!m->sub_cpu)
        return -1;
    if (rl_sched_attach(m->sub_cpu, m->sub_thread) != 0 ||
        rl_m68k_set_line_base(m->sub_thread->ctx, SEGACD_SUB_LINE_BASE) != 0)
        return -1;
    m->sched = s;
    m->main_cpu = main_cpu;
    m->ints.ack = sub_ack;
    m->ints.reset = sub_reset_line;
    m->ints.tas = sub_tas;
    m->ints.miss_reason = sub_miss_reason;
    m->sub_thread->ctx->ints = &m->ints;
    uint32_t index = rl_sched_index(m->sub_cpu);
    rl_sched_route(s, SEGACD_SUB_RUN_LINE, index);
    rl_sched_set_mask(m->sub_cpu, sub_lines(m->sub_thread->ctx->ipl));
    rl_sched_set_irq(m->sub_cpu, sub_irq_enter);
    rl_sched_set_irq_return(m->sub_cpu, sub_irq_return);
    m->dev = (rl_device){
        .name = "segacd",
        .catch_up = dev_catch_up,
        .read = dev_read,
        .write = dev_write,
        .opaque = m,
        .line = RL_LINE_NONE,
    };
    if (rl_sched_add_device(s, &m->dev) != 0)
        return -1;
    if (rl_sched_map(s, SEGACD_SUB_SPACE, SEGACD_SUB_SPACE_SIZE, &m->dev, 0) != 0)
        return -1;
    m->event = (rl_event){.fire = event_fire, .dev = &m->dev, .opaque = m};
    m->dev.now = m->tick;
    post_event(m);
    return 0;
}

static void sub_body(rl_sched_cpu *k, void *arg)
{
    segacd_machine *m = arg;
    rl_sched_run(k);
    rl_ctx *c = m->sub_thread->ctx;
    if (wait_released(m) != 0) {
        m->sub_done = true;
        return;
    }
    m->sub_reset_pending = false;
    m->sub_entered = true;
    m->sub_rc = rl_m68k_run(c, m->sub_mem, rl_m68k_entry(c->variant, 0));
    m->sub_done = true;
    if (rl_event_queued(&m->event))
        rl_sched_cancel(m->sched, &m->event);
    if (m->cfg.sub_exit && m->sub_rc == RL_PENDING && c->pend.kind == RL_PEND_EXIT_PROCESS)
        m->cfg.sub_exit(m->cfg.user, (int)c->pend.code);
}

int segacd_machine_spawn(segacd_machine *m)
{
    if (!m->sub_cpu)
        return -1;
    return rl_sched_spawn(m->sub_cpu, sub_body, m);
}

static bool on_main(const segacd_machine *m)
{
    return m->sched && m->main_cpu && rl_sched_current(m->sched) == m->main_cpu;
}

static void main_sync(segacd_machine *m, uint64_t master, bool shared)
{
    if (!shared)
        return;
    uint64_t now = segacd_machine_tick_of_master(m, master);
    if (on_main(m))
        rl_sched_order(m->main_cpu);
    if (m->sched)
        rl_sched_sync(m->sched, rl_device_bit(&m->dev), now);
    else
        segacd_machine_catch_up(m, now);
}

static uint32_t window(const segacd_machine *m, uint32_t addr)
{
    (void)m;
    return addr & 0x3FFFFFu;
}

static uint16_t exp_read(void *opaque, uint64_t now, uint32_t addr, bool upper, bool lower, uint16_t open)
{
    (void)upper;
    (void)lower;
    segacd_machine *m = opaque;
    uint32_t a = window(m, addr);
    main_sync(m, now, (a & ~(7u << 18)) > 0x01FFFFu);
    uint16_t v = segacd_gate_main_read(&m->gate, a, open);
    if (m->cfg.prg_trace) {
        m->main_activity |= activity(addr, 0xA1200Eu, false);
        poll_read(&m->main_poll, addr, upper, lower, v);
    }
    return v;
}

static void exp_write(void *opaque, uint64_t now, uint32_t addr, bool upper, bool lower, uint16_t data)
{
    segacd_machine *m = opaque;
    uint32_t a = window(m, addr);
    main_sync(m, now, true);
    if (m->cfg.prg_trace) {
        m->main_activity |= activity(addr, 0xA1200Eu, true);
        m->main_poll.matches = 0;
        m->main_poll.wrote = true;
    }
    segacd_gate_main_write(&m->gate, a, upper, lower, data);
    uint32_t w = a & ~(7u << 18) & ~1u;
    if (w >= 0x020000u && w <= 0x03FFFFu && m->gate.request)
        mirror_prg(m, (((uint32_t)m->gate.prg_bank << 17) | (w & 0x1FFFFu)) >> 1);
}

static uint16_t exp_read_io(void *opaque, uint64_t now, uint32_t addr, bool upper, bool lower, uint16_t open)
{
    segacd_machine *m = opaque;
    main_sync(m, now, true);
    uint16_t v = segacd_gate_main_io_read(&m->gate, addr, open);
    if (m->cfg.prg_trace) {
        m->main_activity |= activity(addr, 0xA1200Eu, false);
        poll_read(&m->main_poll, addr, upper, lower, v);
    }
    poll_lines(m);
    return v;
}

static void exp_write_io(void *opaque, uint64_t now, uint32_t addr, bool upper, bool lower, uint16_t data)
{
    segacd_machine *m = opaque;
    main_sync(m, now, true);
    if (m->cfg.prg_trace) {
        m->main_activity |= activity(addr, 0xA1200Eu, true);
        m->main_poll.matches = 0;
        m->main_poll.wrote = true;
    }
    bool held = sub_held(m);
    segacd_gate_main_io_write(&m->gate, addr, upper, lower, data);
    segacd_cdd_trace *trace = m->cfg.cdd_trace;
    if (trace && addr == 0xA12010u && upper && lower && data == m->gate.status[0]) {
        if (!trace->active && data >= 0x6D11u && data <= 0x6D13u && !trace->flags[data - 0x6D11u][0]) {
            trace->active = (uint8_t)(data - 0x6D10u);
            trace->sector = m->cdd.sector;
        } else if (trace->active && data == 0x6D20u + trace->active) {
            uint8_t *flags = trace->flags[trace->active - 1u];
            flags[0] = 1;
            flags[3] = m->cdd.sector > trace->sector;
            flags[4] = m->cdd.sector == trace->sector;
            trace->active = 0;
        }
    }
    poll_lines(m);
    bool now_held = sub_held(m);
    if (held && !now_held) {
        m->release_tick = segacd_machine_tick_of_master(m, now);
        m->main_activity = m->sub_activity = 0;
        m->sub_released = true;
        if (m->sched)
            rl_sched_raise(m->sched, SEGACD_SUB_RUN_LINE);
    } else if (!held && now_held && m->sub_cpu) {
        rl_sched_break(m->sub_cpu);
    }
}

void segacd_machine_expansion(segacd_machine *m, rl_md_expansion *out, const md_cart *cart)
{
    *out = (rl_md_expansion){
        .opaque = m,
        .boot = !cart || !cart->rom || !cart->rom_size,
        .read = exp_read,
        .write = exp_write,
        .read_io = exp_read_io,
        .write_io = exp_write_io,
    };
}

static int16_t sat16(int32_t v) { return (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v); }

size_t segacd_machine_audio_drain(segacd_machine *m, int16_t *out, size_t max)
{
    size_t n = 0;
    while (n < max && m->cdda.count) {
        int16_t f[2];
        if (segacd_cdda_drain(&m->cdda, f, 1) != 1)
            break;
        uint64_t want = scale(m->mix_frames, SEGACD_SUB_HZ, (uint64_t)SEGACD_MIX_RATE * SEGACD_PCM_DIV, false);
        while (m->mix_pcm <= want && m->pcm.count) {
            segacd_pcm_drain(&m->pcm, &m->mix_hold, 1);
            m->mix_pcm++;
        }
        out[2 * n] = sat16(f[0] + (int32_t)(m->mix_hold.left * 32768.0));
        out[2 * n + 1] = sat16(f[1] + (int32_t)(m->mix_hold.right * 32768.0));
        m->mix_frames++;
        n++;
    }
    return n;
}

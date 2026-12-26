/**
 * @file trs80.c
 * @brief TRS-80 Model I, III and 4 memory map, ports, interrupts, cassette
 * and floppy wiring.
 */
#include "trs80.h"

#include <stdlib.h>
#include <string.h>

#define NS_PER_S 1000000000ull
#define M1_NUM 10644500ull
#define M1_DEN 6ull
#define M3_NUM 20275200ull
#define M3_SLOW 10ull
#define M4_FAST 5ull
#define M1_RTC_NS 25000000ull
#define VSYNC_HZ 60ull
#define FDC_HZ 1000000u
#define WAIT_LIMIT_NS 1024000ull
#define M1_MOTOR_NS 3000000000ull
#define M3_MOTOR_NS 2000000000ull

static const int CASS_LEVELS[4] = {0, 1, -1, 0};

uint64_t rl_trs80_ns(const rl_trs80 *m, uint64_t cycle)
{
    if (cycle < m->base_cycle)
        return m->base_ns;
    uint64_t d = cycle - m->base_cycle, unit = NS_PER_S * m->clock_den;
    return m->base_ns + d / m->clock_num * unit + d % m->clock_num * unit / m->clock_num;
}

uint64_t rl_trs80_cycle_at(const rl_trs80 *m, uint64_t ns)
{
    if (ns <= m->base_ns)
        return m->base_cycle;
    uint64_t d = ns - m->base_ns, unit = NS_PER_S * m->clock_den;
    return m->base_cycle + d / unit * m->clock_num + (d % unit * m->clock_num + unit - 1) / unit;
}

static void set_clock(rl_trs80 *m, uint64_t now, uint64_t den)
{
    if (den == m->clock_den)
        return;
    m->base_ns = rl_trs80_ns(m, now);
    m->base_cycle = now;
    m->clock_den = den;
}

static void emit(rl_trs80 *m, uint64_t now, int level)
{
    if (m->audio)
        m->audio(m->audio_user, now, level);
}

static void on_drq(void *user, uint64_t ns, bool level)
{
    (void)ns;
    rl_trs80 *m = user;
    m->drq = level;
}

static void on_intrq(void *user, uint64_t ns, bool level)
{
    (void)ns;
    rl_trs80 *m = user;
    bool rise = level && !m->intrq;
    m->intrq = level;
    if (m->model == RL_TRS80_MODEL1) {
        if (level)
            m->irq |= RL_TRS80_M1_IRQ_FDC;
        else
            m->irq &= (uint8_t)~RL_TRS80_M1_IRQ_FDC;
        return;
    }
    if (rise && (m->nmi_mask & RL_TRS80_NMI_FDC)) {
        m->nmi_latch |= RL_TRS80_NMI_FDC;
        m->nmi_pending = true;
    }
}

static void cass_edge(rl_trs80 *m, int old, int level)
{
    bool fall = old != -1 && level == -1, rise = old == -1 && level != -1;
    if (fall) {
        m->cass_data |= 0x80;
        if (m->model != RL_TRS80_MODEL1 && (m->irq_mask & RL_TRS80_IRQ_CASS_FALL)) {
            m->cass_data &= (uint8_t)~1u;
            m->irq |= RL_TRS80_IRQ_CASS_FALL;
        }
    }
    if (rise && m->model != RL_TRS80_MODEL1 && (m->irq_mask & RL_TRS80_IRQ_CASS_RISE)) {
        m->cass_data |= 1;
        m->irq |= RL_TRS80_IRQ_CASS_RISE;
    }
}

static void tape_run(rl_trs80 *m, uint64_t from_ns, uint64_t to_ns)
{
    if (!m->tape_loaded || !m->cass_motor || to_ns <= from_ns)
        return;
    uint64_t to = m->tape_ns + (to_ns - from_ns);
    uint64_t s = rl_trs80_tape_sample_at(&m->tape, m->tape_ns), end = rl_trs80_tape_sample_at(&m->tape, to);
    for (;;) {
        uint64_t n = rl_trs80_tape_next_change(&m->tape, s);
        if (n == UINT64_MAX || n > end)
            break;
        int level = rl_trs80_tape_level(&m->tape, n);
        cass_edge(m, m->tape_level, level);
        m->tape_level = level;
        s = n;
    }
    m->tape_ns = to;
}

static void motors_off(rl_trs80 *m, uint64_t ns)
{
    for (int i = 0; i < RL_TRS80_DRIVES; i++)
        rl_floppy_mon_w(&m->drives[i], ns, false);
    rl_wd_set_drive(m->fdc, ns, NULL);
    if (m->model != RL_TRS80_MODEL1) {
        rl_wd_set_ready_line(m->fdc, ns, false);
        rl_wd_set_hlt(m->fdc, ns, false);
    }
    m->selected = -1;
    m->motor_on = false;
    if (m->model != RL_TRS80_MODEL1 && (m->nmi_mask & RL_TRS80_NMI_MOTOR)) {
        m->nmi_latch |= RL_TRS80_NMI_MOTOR;
        m->nmi_pending = true;
    }
}

static uint64_t tick_cycle(const rl_trs80 *m, uint64_t k)
{
    if (m->model == RL_TRS80_MODEL1)
        return rl_trs80_cycle_at(m, k * M1_RTC_NS);
    uint64_t t = k * NS_PER_S, base = m->base_ns * VSYNC_HZ;
    if (t <= base)
        return m->base_cycle;
    uint64_t d = t - base, unit = VSYNC_HZ * NS_PER_S * m->clock_den;
    return m->base_cycle + d / unit * m->clock_num + (d % unit * m->clock_num + unit - 1) / unit;
}

static uint64_t next_tick(const rl_trs80 *m) { return tick_cycle(m, m->tick); }

static bool tick_interrupts(const rl_trs80 *m)
{
    if (m->model == RL_TRS80_MODEL1)
        return true;
    if (m->model == RL_TRS80_MODEL4 && m->clock_den == M4_FAST)
        return true;
    return (m->tick & 1u) == 0;
}

static void heartbeat(rl_trs80 *m)
{
    if (m->model == RL_TRS80_MODEL1)
        m->irq |= RL_TRS80_M1_IRQ_RTC;
    else if (m->irq_mask & RL_TRS80_IRQ_RTC)
        m->irq |= RL_TRS80_IRQ_RTC;
}

void rl_trs80_catch_up(rl_trs80 *m, uint64_t now)
{
    if (now <= m->cycle)
        return;
    uint64_t from_ns = rl_trs80_ns(m, m->cycle);
    for (;;) {
        uint64_t tick = next_tick(m);
        uint64_t motor = m->motor_on ? rl_trs80_cycle_at(m, m->motor_off_ns) : UINT64_MAX;
        bool is_tick = tick <= motor;
        uint64_t step = is_tick ? tick : motor;
        if (step > now)
            break;
        uint64_t ns = is_tick ? rl_trs80_ns(m, step) : m->motor_off_ns;
        rl_wd_run(m->fdc, ns);
        tape_run(m, from_ns, ns);
        from_ns = ns;
        if (is_tick) {
            if (tick_interrupts(m))
                heartbeat(m);
            m->tick++;
        } else {
            motors_off(m, m->motor_off_ns);
        }
    }
    uint64_t ns = rl_trs80_ns(m, now);
    rl_wd_run(m->fdc, ns);
    tape_run(m, from_ns, ns);
    m->cycle = now;
}

static uint64_t enter(rl_trs80 *m, uint64_t now)
{
    if (now < m->cycle)
        now = m->cycle;
    rl_trs80_catch_up(m, now);
    if (!m->wait)
        return now;
    m->wait = false;
    if (m->drq || m->intrq)
        return now;
    uint64_t t = rl_trs80_ns(m, now), limit = m->wait_ns + WAIT_LIMIT_NS;
    if (t >= limit)
        return now;
    while (!m->drq && !m->intrq) {
        uint64_t n = rl_wd_next_event(m->fdc, t);
        if (n == UINT64_MAX || n > limit) {
            t = limit;
            break;
        }
        rl_wd_run(m->fdc, n);
        t = n;
    }
    uint64_t release = rl_trs80_cycle_at(m, t);
    if (release > now) {
        m->stall += release - now;
        now = release;
        rl_trs80_catch_up(m, now);
    }
    return now;
}

uint64_t rl_trs80_take_stall(rl_trs80 *m)
{
    uint64_t s = m->stall;
    m->stall = 0;
    return s;
}

static void update_banks(rl_trs80 *m)
{
    unsigned idx = (m->opreg >> 4) & 7u;
    if (m->ram_len >= 0x20000) {
        m->low32 = idx >= 6 ? 0x10000u + (idx - 6) * 0x8000u : 0u;
        m->high32 = idx == 2 || idx == 3 ? 0x10000u + (idx - 2) * 0x8000u : 0x8000u;
    } else {
        m->low32 = 0;
        m->high32 = 0x8000;
    }
}

static unsigned m4_map(const rl_trs80 *m)
{
    if (m->model != RL_TRS80_MODEL4 || m->ram_len < 0x10000)
        return 0;
    return m->opreg & 3u;
}

static uint8_t *ram_at(rl_trs80 *m, uint16_t a)
{
    size_t off;
    if (m->model == RL_TRS80_MODEL4 && m->ram_len >= 0x10000)
        off = a < 0x8000 ? (size_t)m->low32 + a : (size_t)m->high32 + (a - 0x8000u);
    else if (a >= 0x4000)
        off = (size_t)a - 0x4000u;
    else
        return NULL;
    return off < m->ram_len ? &m->ram[off] : NULL;
}

static uint8_t keyboard(const rl_trs80 *m, uint16_t a)
{
    uint8_t v = 0;
    for (unsigned i = 0; i < 8; i++)
        if ((a >> i) & 1u)
            v |= m->keys[i];
    return v;
}

static uint8_t *vram_at(rl_trs80 *m, uint16_t a)
{
    if (m->model == RL_TRS80_MODEL4)
        return &m->vram[((m->mode & RL_TRS80_MODE_PAGE) ? 0x400u : 0u) | (a & 0x3FFu)];
    return &m->vram[a & 0x3FFu];
}

static uint8_t rom_at(const rl_trs80 *m, uint16_t a) { return a < m->rom_len ? m->rom[a] : 0xFF; }

typedef enum { R_NONE, R_ROM, R_RAM, R_VRAM, R_KEYS, R_PRINTER, R_IRQ, R_DRIVES, R_CASS_UNIT, R_FDC } region;

static region decode(rl_trs80 *m, uint16_t a, uint8_t **p)
{
    *p = NULL;
    if (m->model == RL_TRS80_MODEL1) {
        if (a < 0x3000)
            return R_ROM;
        if (a < 0x37E0)
            return R_NONE;
        if (a < 0x37E4)
            return R_IRQ;
        if (a < 0x37E8)
            return R_CASS_UNIT;
        if (a < 0x37EC)
            return R_PRINTER;
        if (a < 0x37F0)
            return R_FDC;
        if (a < 0x3800)
            return R_NONE;
        if (a < 0x3C00)
            return R_KEYS;
        if (a < 0x4000) {
            *p = vram_at(m, a);
            return R_VRAM;
        }
        *p = ram_at(m, a);
        return *p ? R_RAM : R_NONE;
    }
    unsigned map = m4_map(m);
    if (map == 2) {
        if (a >= 0xF800) {
            *p = &m->vram[a - 0xF800u];
            return R_VRAM;
        }
        if (a >= 0xF400)
            return R_KEYS;
    } else if (map != 3) {
        if (a < 0x3800) {
            if (map == 0)
                return a == 0x37E8 || a == 0x37E9 ? R_PRINTER : R_ROM;
        } else if (a < 0x3C00) {
            return R_KEYS;
        } else if (a < 0x4000) {
            *p = vram_at(m, a);
            return R_VRAM;
        }
    }
    *p = ram_at(m, a);
    return *p ? R_RAM : R_NONE;
}

uint8_t rl_trs80_peek(const rl_trs80 *m, uint16_t addr)
{
    uint8_t *p;
    rl_trs80 *mm = (rl_trs80 *)m;
    switch (decode(mm, addr, &p)) {
    case R_ROM:
        return rom_at(m, addr);
    case R_RAM:
    case R_VRAM:
        return *p;
    case R_KEYS:
        return keyboard(m, addr);
    case R_PRINTER:
        return m->printer_status;
    case R_IRQ:
        return m->irq;
    case R_FDC:
        return (uint8_t)(rl_wd_peek(m->fdc, addr & 3u) ^ 0xFFu);
    default:
        return 0xFF;
    }
}

uint8_t rl_trs80_read(rl_trs80 *m, uint16_t addr, uint64_t now)
{
    now = enter(m, now);
    uint8_t *p;
    switch (decode(m, addr, &p)) {
    case R_ROM:
        return rom_at(m, addr);
    case R_RAM:
    case R_VRAM:
        return *p;
    case R_KEYS:
        return keyboard(m, addr);
    case R_PRINTER:
        return m->printer_status;
    case R_IRQ: {
        uint8_t v = m->irq;
        m->irq = 0;
        return v;
    }
    case R_FDC:
        return (uint8_t)(rl_wd_read(m->fdc, rl_trs80_ns(m, now), addr & 3u) ^ 0xFFu);
    default:
        return 0xFF;
    }
}

static void select_drive(rl_trs80 *m, uint64_t now, uint8_t v)
{
    uint64_t ns = rl_trs80_ns(m, now);
    int sel = -1;
    for (int i = 0; i < RL_TRS80_DRIVES; i++)
        if ((v >> i) & 1u)
            sel = i;
    m->selected = sel;
    if (m->model != RL_TRS80_MODEL1) {
        rl_wd_set_ready_line(m->fdc, ns, sel >= 0);
        rl_wd_set_hlt(m->fdc, ns, sel >= 0);
    }
    if (sel < 0) {
        rl_wd_set_drive(m->fdc, ns, NULL);
        return;
    }
    rl_floppy_drive *d = &m->drives[sel];
    rl_wd_set_drive(m->fdc, ns, d);
    rl_floppy_mon_w(d, ns, true);
    rl_floppy_ss_w(d, ns, (v >> 4) & 1u);
    rl_wd_set_side(m->fdc, ns, (v >> 4) & 1u);
    m->motor_on = true;
    m->motor_off_ns = ns + (m->model == RL_TRS80_MODEL1 ? M1_MOTOR_NS : M3_MOTOR_NS);
}

void rl_trs80_write(rl_trs80 *m, uint16_t addr, uint8_t value, uint64_t now)
{
    now = enter(m, now);
    uint8_t *p;
    switch (decode(m, addr, &p)) {
    case R_RAM:
    case R_VRAM:
        *p = value;
        break;
    case R_PRINTER:
        m->printer_data = value;
        break;
    case R_IRQ:
        select_drive(m, now, value);
        rl_wd_set_single_density(m->fdc, rl_trs80_ns(m, now), true);
        break;
    case R_CASS_UNIT:
        m->cass_unit = value;
        break;
    case R_FDC:
        rl_wd_write(m->fdc, rl_trs80_ns(m, now), addr & 3u, (uint8_t)(value ^ 0xFFu));
        break;
    default:
        break;
    }
}

static void cass_out(rl_trs80 *m, uint64_t now, uint8_t v)
{
    int level = CASS_LEVELS[v & 3u];
    if (level != m->cass_out) {
        m->cass_out = level;
        emit(m, now, level);
    }
}

static void cass_motor(rl_trs80 *m, bool on) { m->cass_motor = on; }

static uint8_t m3_in(rl_trs80 *m, uint8_t p, uint64_t now)
{
    uint64_t ns = rl_trs80_ns(m, now);
    if (p >= 0xE0 && p <= 0xE3)
        return (uint8_t)~(m->irq_mask & m->irq);
    if (p >= 0xE4 && p <= 0xE7) {
        uint8_t data = (uint8_t)(m->nmi_latch | (m->intrq ? RL_TRS80_NMI_FDC : 0u));
        m->nmi_latch = 0;
        m->nmi_pending = false;
        return (uint8_t)~(m->nmi_mask & data);
    }
    if (p >= 0xEC && p <= 0xEF) {
        m->irq &= (uint8_t)~RL_TRS80_IRQ_RTC;
        return 0;
    }
    if (p >= 0xF0 && p <= 0xF3)
        return rl_wd_read(m->fdc, ns, p & 3u);
    if (p >= 0xF8 && p <= 0xFB)
        return m->printer_status;
    if (p >= 0xFC) {
        m->irq &= (uint8_t)~(RL_TRS80_IRQ_CASS_RISE | RL_TRS80_IRQ_CASS_FALL);
        return (uint8_t)(m->port_ec | m->cass_data);
    }
    return 0xFF;
}

uint8_t rl_trs80_in(rl_trs80 *m, uint16_t port, uint64_t now)
{
    now = enter(m, now);
    uint8_t p = (uint8_t)port;
    if (m->model == RL_TRS80_MODEL1) {
        if (p != 0xFF)
            return 0xFF;
        return (uint8_t)((m->m1_wide ? 0u : 0x40u) | (m->cass_data & 0x80u) | 0x3Fu);
    }
    return m3_in(m, p, now);
}

static void m4_out(rl_trs80 *m, uint8_t p, uint8_t v, uint64_t now)
{
    if (p >= 0x84 && p <= 0x87) {
        m->opreg = v;
        m->mode = (uint8_t)((m->mode & 0x73u) | (v & 0x8Cu));
        update_banks(m);
    } else if (p >= 0x88 && p <= 0x8B) {
        if (!(p & 1u)) {
            m->crtc_reg = v & 0x1Fu;
        } else if (m->crtc_reg < sizeof m->crtc) {
            m->crtc[m->crtc_reg] = v;
            if (m->crtc_reg == 12)
                m->start_address = (uint16_t)((m->start_address & 0x00FFu) | (v << 8));
            else if (m->crtc_reg == 13)
                m->start_address = (uint16_t)((m->start_address & 0xFF00u) | v);
        }
    } else if (p >= 0x90 && p <= 0x93) {
        int level = (v & 1u) ? 0 : 1;
        if (level != m->speaker) {
            m->speaker = level;
            emit(m, now, level);
        }
    }
}

static void m3_out(rl_trs80 *m, uint8_t p, uint8_t v, uint64_t now)
{
    uint64_t ns = rl_trs80_ns(m, now);
    if (p >= 0xE0 && p <= 0xE3) {
        m->irq_mask = v;
    } else if (p >= 0xE4 && p <= 0xE7) {
        m->nmi_mask = v;
        m->nmi_pending = false;
    } else if (p >= 0xEC && p <= 0xEF) {
        if (m->model == RL_TRS80_MODEL4)
            set_clock(m, now, (v & 0x40u) ? M4_FAST : M3_SLOW);
        m->mode = (uint8_t)((m->mode & 0xDEu) | ((v & 0x04u) ? RL_TRS80_MODE_WIDE : 0u) |
                            ((v & 0x08u) ? RL_TRS80_MODE_ALT : 0u));
        cass_motor(m, (v & 0x02u) != 0);
        m->port_ec = v & 0x7Eu;
    } else if (p >= 0xF0 && p <= 0xF3) {
        rl_wd_write(m->fdc, ns, p & 3u, v);
    } else if (p >= 0xF4 && p <= 0xF7) {
        select_drive(m, now, v);
        rl_wd_set_single_density(m->fdc, ns, !(v & 0x80u));
        m->wait = (v & 0x40u) && !m->drq && !m->intrq;
        m->wait_ns = ns;
    } else if (p >= 0xF8 && p <= 0xFB) {
        m->printer_data = v;
    } else if (p >= 0xFC) {
        cass_out(m, now, v);
        m->cass_data &= 0x7Fu;
    } else if (m->model == RL_TRS80_MODEL4) {
        m4_out(m, p, v, now);
    }
}

void rl_trs80_out(rl_trs80 *m, uint16_t port, uint8_t value, uint64_t now)
{
    now = enter(m, now);
    uint8_t p = (uint8_t)port;
    if (m->model != RL_TRS80_MODEL1) {
        m3_out(m, p, value, now);
        return;
    }
    if (p != 0xFF)
        return;
    cass_out(m, now, value);
    cass_motor(m, (value & 0x04u) != 0);
    m->cass_data = 0;
    m->m1_wide = (value & 0x08u) != 0;
}

uint8_t rl_trs80_pending(rl_trs80 *m, uint64_t now)
{
    rl_trs80_catch_up(m, now);
    uint8_t v = 0;
    bool irq = m->model == RL_TRS80_MODEL1 ? m->irq != 0 : (m->irq & m->irq_mask) != 0;
    if (irq)
        v |= RL_TRS80_PEND_INT;
    if (m->nmi_pending)
        v |= RL_TRS80_PEND_NMI;
    return v;
}

void rl_trs80_ack(rl_trs80 *m, uint8_t pend_bit)
{
    if (pend_bit & RL_TRS80_PEND_NMI)
        m->nmi_pending = false;
}

uint64_t rl_trs80_next_event(rl_trs80 *m, uint64_t now)
{
    rl_trs80_catch_up(m, now);
    uint64_t best = next_tick(m);
    if (best <= now)
        best = now + 1;
    uint64_t ns = rl_trs80_ns(m, now);
    uint64_t w = rl_wd_next_event(m->fdc, ns);
    if (w != UINT64_MAX) {
        uint64_t c = rl_trs80_cycle_at(m, w);
        if (c <= now)
            c = now + 1;
        if (c < best)
            best = c;
    }
    if (m->motor_on) {
        uint64_t c = rl_trs80_cycle_at(m, m->motor_off_ns);
        if (c <= now)
            c = now + 1;
        if (c < best)
            best = c;
    }
    if (m->tape_loaded && m->cass_motor && m->model != RL_TRS80_MODEL1 &&
        (m->irq_mask & (RL_TRS80_IRQ_CASS_RISE | RL_TRS80_IRQ_CASS_FALL))) {
        uint64_t s = rl_trs80_tape_sample_at(&m->tape, m->tape_ns);
        uint64_t n = rl_trs80_tape_next_change(&m->tape, s);
        if (n != UINT64_MAX) {
            uint64_t at = ns + (rl_trs80_tape_ns(&m->tape, n) - m->tape_ns);
            uint64_t c = rl_trs80_cycle_at(m, at);
            if (c <= now)
                c = now + 1;
            if (c < best)
                best = c;
        }
    }
    return best;
}

void rl_trs80_key(rl_trs80 *m, unsigned row, unsigned bit, bool down)
{
    if (row >= 8 || bit >= 8)
        return;
    if (down)
        m->keys[row] |= (uint8_t)(1u << bit);
    else
        m->keys[row] &= (uint8_t)~(1u << bit);
}

void rl_trs80_set_audio(rl_trs80 *m, rl_trs80_audio_fn fn, void *user)
{
    m->audio = fn;
    m->audio_user = user;
}

void rl_trs80_insert_tape(rl_trs80 *m, const uint8_t *bytes, size_t len, bool level1, uint64_t now)
{
    enter(m, now);
    m->tape_loaded = bytes != NULL;
    m->tape_ns = 0;
    m->tape_level = 0;
    if (bytes)
        rl_trs80_tape_init(&m->tape, bytes, len, level1);
}

void rl_trs80_insert_disk(rl_trs80 *m, unsigned unit, rl_floppy_image *img, uint64_t now)
{
    if (unit >= RL_TRS80_DRIVES)
        return;
    now = enter(m, now);
    uint64_t ns = rl_trs80_ns(m, now);
    if (img)
        rl_floppy_drive_insert(&m->drives[unit], ns, img);
    else
        rl_floppy_drive_eject(&m->drives[unit], ns);
}

void rl_trs80_reset(rl_trs80 *m, uint64_t now)
{
    now = enter(m, now);
    uint64_t ns = rl_trs80_ns(m, now);
    memset(m->keys, 0, sizeof m->keys);
    m->clock_den = m->model == RL_TRS80_MODEL1 ? M1_DEN : M3_SLOW;
    m->base_cycle = now;
    m->base_ns = ns;
    m->stall = 0;
    m->tick = m->model == RL_TRS80_MODEL1 ? ns / M1_RTC_NS + 1 : ns * VSYNC_HZ / NS_PER_S + 1;
    m->irq = 0;
    m->irq_mask = 0;
    m->nmi_mask = 0;
    m->nmi_latch = 0;
    m->nmi_pending = false;
    m->mode = 0;
    m->m1_wide = false;
    m->port_ec = 0;
    m->opreg = 0;
    m->crtc_reg = 0;
    memset(m->crtc, 0, sizeof m->crtc);
    m->start_address = 0;
    update_banks(m);
    m->cass_out = 0;
    m->speaker = 0;
    m->cass_motor = false;
    m->cass_data = 0;
    m->wait = false;
    motors_off(m, ns);
    m->nmi_latch = 0;
    m->nmi_pending = false;
    rl_wd_reset(m->fdc, ns);
    rl_wd_set_single_density(m->fdc, ns, true);
}

bool rl_trs80_init(rl_trs80 *m, rl_trs80_model model, const uint8_t *rom, size_t rom_len, const uint8_t *chargen,
                   size_t chargen_len, size_t ram_size)
{
    memset(m, 0, sizeof *m);
    m->model = model;
    size_t rom_max = model == RL_TRS80_MODEL1 ? 0x3000u : RL_TRS80_ROM_MAX;
    if (rom) {
        m->rom_len = rom_len < rom_max ? rom_len : rom_max;
        memcpy(m->rom, rom, m->rom_len);
    }
    m->chargen = chargen;
    m->chargen_len = chargen ? chargen_len : 0;
    size_t ram_max = model == RL_TRS80_MODEL4 ? RL_TRS80_RAM_MAX : 0xC000u;
    m->ram_len = ram_size < ram_max ? ram_size : ram_max;
    m->ram = calloc(m->ram_len ? m->ram_len : 1, 1);
    m->fdc = rl_wd_new(model == RL_TRS80_MODEL1 ? RL_WD_FD1771 : RL_WD_FD1793, FDC_HZ, 0x7258u);
    if (!m->ram || !m->fdc) {
        rl_trs80_free(m);
        return false;
    }
    rl_wd_callbacks(m->fdc, on_drq, on_intrq, m);
    const rl_floppy_drive_type *type = model == RL_TRS80_MODEL1 ? &rl_floppy_525_ss40 : &rl_floppy_525_ds40;
    for (int i = 0; i < RL_TRS80_DRIVES; i++)
        rl_floppy_drive_init(&m->drives[i], type, (uint64_t)i + 1u);
    m->clock_num = model == RL_TRS80_MODEL1 ? M1_NUM : M3_NUM;
    m->clock_den = model == RL_TRS80_MODEL1 ? M1_DEN : M3_SLOW;
    m->printer_status = 0x30;
    m->selected = -1;
    rl_trs80_reset(m, 0);
    return true;
}

void rl_trs80_free(rl_trs80 *m)
{
    if (m->fdc) {
        for (int i = 0; i < RL_TRS80_DRIVES; i++)
            rl_floppy_drive_free(&m->drives[i]);
        rl_wd_free(m->fdc);
    }
    free(m->ram);
    m->ram = NULL;
    m->fdc = NULL;
}

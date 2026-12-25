/**
 * @file ep.c
 * @brief Dave's paging, interrupts, sound and ports, Nick's line timing,
 * the wait states and the EXDOS card (ep.h).
 */
#include "ep.h"

#include <stdlib.h>
#include <string.h>

#define VRAM_SIZE 0x10000u
#define BUF_FRAMES 128u

static const uint8_t poly_taps[4][2] = {{17, 14}, {15, 14}, {11, 9}, {9, 5}};

uint64_t rl_ep_ns(uint64_t cycle)
{
    return cycle * 250u;
}

uint64_t rl_ep_cycle_at(uint64_t ns)
{
    return (ns + 249u) / 250u;
}

static uint8_t lfsr(uint32_t *s, unsigned len, unsigned tap)
{
    uint32_t mask = (1u << len) - 1u;
    uint32_t v = *s & mask;
    if (!v)
        v = mask;
    uint32_t bit = ((v >> (len - 1u)) ^ (v >> (tap - 1u))) & 1u;
    *s = ((v << 1) | bit) & mask;
    return (uint8_t)bit;
}

static uint8_t lfsr8(uint8_t *s, unsigned len, unsigned tap)
{
    uint32_t v = *s;
    uint8_t bit = lfsr(&v, len, tap);
    *s = (uint8_t)v;
    return bit;
}

static uint16_t tone_period(const rl_ep *m, unsigned ch)
{
    return (uint16_t)(m->regs[ch * 2u] | ((m->regs[ch * 2u + 1u] & 0x0Fu) << 8));
}

static unsigned timer_sel(const rl_ep *m)
{
    return (m->regs[7] >> 5) & 3u;
}

static uint64_t timer_period(unsigned sel)
{
    return sel == 0 ? RL_EP_KHZ_T : RL_EP_50HZ_T;
}

static void timer_fire(rl_ep *m)
{
    m->irq_status ^= RL_EP_INT_TIMER;
    m->irq_status |= RL_EP_INT_TIMER_LATCH;
}

static void levels(const rl_ep *m, unsigned *l, unsigned *r)
{
    uint8_t out[4] = {m->tone[0].out, m->tone[1].out, m->tone[2].out, m->noise_out};
    unsigned left = 0, right = 0;
    for (unsigned i = 0; i < 4; i++) {
        if (out[i]) {
            left += m->regs[8u + i] & 0x3Fu;
            right += m->regs[12u + i] & 0x3Fu;
        }
    }
    if (m->regs[7] & 0x08u)
        left = m->regs[8] & 0x3Fu;
    if (m->regs[7] & 0x10u)
        right = m->regs[12] & 0x3Fu;
    *l = left;
    *r = right;
}

void rl_ep_levels(const rl_ep *m, unsigned *left, unsigned *right)
{
    levels(m, left, right);
}

void rl_ep_flush_sound(rl_ep *m)
{
    if (m->buf_frames && m->sound)
        m->sound(m->sound_user, m->sample_cycle, m->buf, m->buf_frames);
    m->sample_cycle += (uint64_t)m->buf_frames * RL_EP_SAMPLE_T;
    m->buf_frames = 0;
}

static void sound_tick(rl_ep *m, uint64_t t)
{
    bool swap = (m->regs[6] & 0x10u) != 0;
    unsigned len = (m->regs[6] >> 2) & 3u;
    uint8_t p4 = lfsr8(&m->poly4, 4, 3);
    uint8_t p5 = lfsr8(&m->poly5, 5, 3);
    uint8_t p7 = 0, pn = 0;
    if (!swap)
        p7 = lfsr8(&m->poly7, 7, 6);
    else
        pn = lfsr(&m->polyn, poly_taps[len][0], poly_taps[len][1]);

    uint8_t old_raw[3], rise[3];
    for (unsigned i = 0; i < 3; i++) {
        rl_ep_tone *c = &m->tone[i];
        old_raw[i] = c->raw;
        if (m->regs[7] & (1u << i)) {
            c->count = tone_period(m, i);
            c->raw = 0;
        } else if (c->count == 0) {
            c->count = tone_period(m, i);
            unsigned dist = (m->regs[i * 2u + 1u] >> 4) & 3u;
            if (dist == 0)
                c->raw ^= 1u;
            else if (dist == 1)
                c->raw = p4;
            else if (dist == 2)
                c->raw = p5;
            else
                c->raw = swap ? pn : p7;
            unsigned sel = timer_sel(m);
            if (sel >= 2 && sel - 2u == i)
                timer_fire(m);
        } else {
            c->count--;
        }
        rise[i] = (uint8_t)(c->raw && !old_raw[i]);
    }

    unsigned src = m->regs[6] & 3u;
    bool nclk = false;
    if (src == 0) {
        if (++m->noise_div >= 8u) {
            m->noise_div = 0;
            nclk = true;
        }
    } else {
        nclk = rise[src - 1u] != 0;
    }
    uint8_t old_noise = m->noise_raw;
    if (nclk) {
        if (!swap)
            m->noise_raw = lfsr(&m->polyn, poly_taps[len][0], poly_taps[len][1]);
        else
            m->noise_raw = lfsr8(&m->poly7, 7, 6);
    }
    uint8_t nrise = (uint8_t)(m->noise_raw && !old_noise);

    static const unsigned hp_clock[3] = {1, 2, 3};
    static const unsigned ring_src[3] = {2, 3, 0};
    uint8_t raws[4] = {m->tone[0].raw, m->tone[1].raw, m->tone[2].raw, m->noise_raw};
    uint8_t rises[4] = {rise[0], rise[1], rise[2], nrise};
    for (unsigned i = 0; i < 3; i++) {
        rl_ep_tone *c = &m->tone[i];
        uint8_t r1 = m->regs[i * 2u + 1u];
        uint8_t o = c->raw;
        if (rises[hp_clock[i]])
            c->hp = c->raw;
        if (r1 & 0x40u)
            o ^= c->hp;
        if (r1 & 0x80u)
            o ^= raws[ring_src[i]];
        c->out = o;
    }
    uint8_t x = m->noise_raw;
    if (rise[2])
        m->noise_lp = m->noise_raw;
    if (m->regs[6] & 0x20u)
        x = m->noise_lp;
    if (rise[0])
        m->noise_hp = x;
    if (m->regs[6] & 0x40u)
        x ^= m->noise_hp;
    if (m->regs[6] & 0x80u)
        x ^= m->tone[1].raw;
    m->noise_out = x;

    unsigned l, r;
    levels(m, &l, &r);
    m->acc[0] += l;
    m->acc[1] += r;
    if (++m->sample_ticks >= RL_EP_SAMPLE_TICKS) {
        if (m->buf_frames == 0)
            m->sample_cycle = t;
        m->buf[m->buf_frames * 2u] = (int16_t)(m->acc[0] * RL_EP_SAMPLE_SCALE / RL_EP_SAMPLE_TICKS);
        m->buf[m->buf_frames * 2u + 1u] = (int16_t)(m->acc[1] * RL_EP_SAMPLE_SCALE / RL_EP_SAMPLE_TICKS);
        m->buf_frames++;
        m->acc[0] = m->acc[1] = 0;
        m->sample_ticks = 0;
        if (m->buf_frames == BUF_FRAMES)
            rl_ep_flush_sound(m);
    }
}

static void nick_line(rl_ep *m)
{
    bool v = rl_nick_line(&m->nick);
    if (v && !(m->irq_status & RL_EP_INT_INT1))
        m->irq_status |= RL_EP_INT_INT1_LATCH;
    if (v)
        m->irq_status |= RL_EP_INT_INT1;
    else
        m->irq_status &= (uint8_t)~RL_EP_INT_INT1;
}

void rl_ep_catch_up(rl_ep *m, uint64_t now)
{
    for (;;) {
        uint64_t t = m->next_tick;
        if (m->next_line < t)
            t = m->next_line;
        if (m->next_timer < t)
            t = m->next_timer;
        if (m->next_1hz < t)
            t = m->next_1hz;
        if (t > now)
            break;
        if (m->next_line == t) {
            nick_line(m);
            m->next_line += RL_NICK_LINE_T;
        }
        if (m->next_timer == t) {
            timer_fire(m);
            m->next_timer += timer_period(timer_sel(m));
        }
        if (m->next_1hz == t) {
            m->irq_status ^= RL_EP_INT_1HZ;
            m->irq_status |= RL_EP_INT_1HZ_LATCH;
            m->next_1hz += RL_EP_1HZ_T;
        }
        if (m->next_tick == t) {
            sound_tick(m, t);
            m->next_tick += RL_EP_TICK_T;
        }
    }
    if (m->fdc)
        rl_wd_run(m->fdc, rl_ep_ns(now));
    if (now > m->cycle)
        m->cycle = now;
}

bool rl_ep_int(rl_ep *m, uint64_t now)
{
    rl_ep_catch_up(m, now);
    return (m->irq_status & (uint8_t)(m->irq_enable << 1) & RL_EP_INT_LATCHES) != 0;
}

uint64_t rl_ep_next_event(rl_ep *m, uint64_t now)
{
    rl_ep_catch_up(m, now);
    uint64_t best = m->next_line;
    if (m->next_timer < best)
        best = m->next_timer;
    if (m->next_1hz < best)
        best = m->next_1hz;
    unsigned sel = timer_sel(m);
    if (sel >= 2 && !(m->regs[7] & (1u << (sel - 2u)))) {
        uint64_t e = m->next_tick + (uint64_t)m->tone[sel - 2u].count * RL_EP_TICK_T;
        if (e < best)
            best = e;
    }
    if (m->fdc) {
        uint64_t w = rl_wd_next_event(m->fdc, rl_ep_ns(now));
        if (w != UINT64_MAX) {
            uint64_t c = rl_ep_cycle_at(w);
            if (c <= now)
                c = now + 1u;
            if (c < best)
                best = c;
        }
    }
    if (best <= now)
        best = now + 1u;
    return best;
}

uint32_t rl_ep_physical(const rl_ep *m, uint16_t addr)
{
    return ((uint32_t)m->page[addr >> 14] << 14) | (addr & 0x3FFFu);
}

uint8_t rl_ep_peek(const rl_ep *m, uint16_t addr)
{
    const uint8_t *s = m->seg[m->page[addr >> 14]];
    return s ? s[addr & 0x3FFFu] : 0xFFu;
}

uint8_t rl_ep_read(rl_ep *m, uint16_t addr, uint64_t now)
{
    (void)now;
    return rl_ep_peek(m, addr);
}

void rl_ep_write(rl_ep *m, uint16_t addr, uint8_t value, uint64_t now)
{
    uint8_t seg = m->page[addr >> 14];
    if (!m->seg_ram[seg])
        return;
    if (seg >= 0xFCu)
        rl_ep_catch_up(m, now);
    m->seg[seg][addr & 0x3FFFu] = value;
}

uint64_t rl_ep_slot_start(const rl_ep *m, uint64_t now)
{
    uint64_t rel = now - m->epoch;
    uint64_t k = rel * RL_NICK_SLOTS / RL_NICK_LINE_T;
    return m->epoch + (k * RL_NICK_LINE_T + RL_NICK_SLOTS - 1u) / RL_NICK_SLOTS;
}

uint64_t rl_ep_next_slot(const rl_ep *m, uint64_t now)
{
    uint64_t rel = now - m->epoch;
    uint64_t k = rel * RL_NICK_SLOTS / RL_NICK_LINE_T + 1u;
    return m->epoch + (k * RL_NICK_LINE_T + RL_NICK_SLOTS - 1u) / RL_NICK_SLOTS;
}

unsigned rl_ep_mem_wait(const rl_ep *m, uint16_t addr, uint64_t now, bool m1)
{
    uint8_t seg = m->page[addr >> 14];
    bool video = (m->bf & 1u) ? seg >= 0x08u : seg >= 0xFCu;
    if (video) {
        if (rl_ep_slot_start(m, now) == now)
            return 0;
        return (unsigned)(rl_ep_next_slot(m, now) - now);
    }
    switch ((m->bf >> 2) & 3u) {
    case 0:
        return 1;
    case 1:
        return m1 ? 1u : 0u;
    default:
        return 0;
    }
}

static uint8_t key_row(const rl_ep *m, unsigned row)
{
    uint8_t k = m->keys[row];
    if (row == 7) {
        uint8_t j = m->joy[0];
        if (j & RL_EP_JOY_DOWN)
            k |= 0x02u;
        if (j & RL_EP_JOY_RIGHT)
            k |= 0x04u;
        if (j & RL_EP_JOY_UP)
            k |= 0x08u;
        if (j & RL_EP_JOY_LEFT)
            k |= 0x20u;
    }
    if (row == 8 && (m->joy[0] & RL_EP_JOY_FIRE))
        k |= 0x40u;
    return (uint8_t)~k;
}

static uint8_t rd1(const rl_ep *m)
{
    uint8_t d = 0x07u;
    unsigned row = m->b5 & 0x0Fu;
    static const uint8_t order[5] = {RL_EP_JOY_FIRE, RL_EP_JOY_UP, RL_EP_JOY_DOWN, RL_EP_JOY_LEFT, RL_EP_JOY_RIGHT};
    if (row < 5) {
        if (m->joy[1] & order[row])
            d &= (uint8_t)~0x01u;
        if (m->joy[2] & order[row])
            d &= (uint8_t)~0x02u;
    }
    if (m->printer_busy)
        d |= 0x08u;
    if (m->serial_data)
        d |= 0x10u;
    if (m->serial_status)
        d |= 0x20u;
    if (!m->tape_level)
        d |= 0xC0u;
    return d;
}

static uint8_t exdos_status(rl_ep *m, uint64_t ns)
{
    uint8_t d = 0;
    if (rl_wd_intrq(m->fdc, ns))
        d |= 0x02u;
    if (rl_wd_drq(m->fdc, ns))
        d |= 0x80u;
    if (m->selected < 0 || !m->changed[m->selected])
        d |= 0x40u;
    return d;
}

static void exdos_latch(rl_ep *m, uint8_t v, uint64_t ns)
{
    m->exdos = v;
    int sel = -1;
    for (int n = 0; n < RL_EP_DRIVES; n++)
        if (v & (1u << n))
            sel = n;
    m->selected = sel;
    rl_wd_set_drive(m->fdc, ns, sel >= 0 ? &m->drives[sel] : NULL);
    unsigned side = (v >> 4) & 1u;
    if (sel >= 0)
        rl_floppy_ss_w(&m->drives[sel], ns, side);
    rl_wd_set_side(m->fdc, ns, side);
    rl_wd_set_single_density(m->fdc, ns, (v & 0x20u) != 0);
    if (sel >= 0 && (v & 0x40u))
        m->changed[sel] = false;
}

uint8_t rl_ep_in(rl_ep *m, uint16_t port, uint64_t now)
{
    uint8_t low = (uint8_t)port;
    rl_ep_catch_up(m, now);
    if ((low & 0xF8u) == 0x10u && !(low & 0x08u)) {
        uint64_t ns = rl_ep_ns(now);
        return rl_wd_read(m->fdc, ns, low & 3u);
    }
    if ((low & 0xFBu) == 0x18u)
        return exdos_status(m, rl_ep_ns(now));
    switch (low) {
    case 0xB0:
    case 0xB1:
    case 0xB2:
    case 0xB3:
        return m->page[low & 3u];
    case 0xB4:
        return m->irq_status;
    case 0xB5: {
        unsigned row = m->b5 & 0x0Fu;
        return row < 10u ? key_row(m, row) : 0xFFu;
    }
    case 0xB6:
        return rd1(m);
    default:
        return 0xFFu;
    }
}

static void write_a7(rl_ep *m, uint8_t v, uint64_t now)
{
    unsigned old_sel = timer_sel(m);
    m->regs[7] = v;
    unsigned sel = timer_sel(m);
    if (sel != old_sel)
        m->next_timer = sel < 2 ? now + timer_period(sel) : UINT64_MAX;
    for (unsigned i = 0; i < 3; i++)
        if (v & (1u << i)) {
            m->tone[i].count = tone_period(m, i);
            m->tone[i].raw = 0;
            m->tone[i].out = 0;
        }
}

void rl_ep_out(rl_ep *m, uint16_t port, uint8_t value, uint64_t now)
{
    uint8_t low = (uint8_t)port;
    rl_ep_catch_up(m, now);
    if ((low & 0xF8u) == 0x10u && !(low & 0x08u)) {
        rl_wd_write(m->fdc, rl_ep_ns(now), low & 3u, value);
        return;
    }
    if ((low & 0xFBu) == 0x18u) {
        exdos_latch(m, value, rl_ep_ns(now));
        return;
    }
    if (low >= 0x80u && low <= 0x83u) {
        rl_nick_write(&m->nick, low & 3u, value);
        return;
    }
    if (low >= 0xA0u && low <= 0xAFu) {
        if (low == 0xA7u)
            write_a7(m, value, now);
        else
            m->regs[low & 0x1Fu] = value;
        return;
    }
    switch (low) {
    case 0xB0:
    case 0xB1:
    case 0xB2:
    case 0xB3:
        m->page[low & 3u] = value;
        m->regs[low & 0x1Fu] = value;
        break;
    case 0xB4:
        m->irq_enable = value;
        m->irq_status &= (uint8_t)~(value & RL_EP_INT_LATCHES);
        m->regs[0x14] = value;
        break;
    case 0xB5:
        if ((value & 0x10u) && !(m->b5 & 0x10u) && m->printer)
            m->printer(m->printer_user, now, m->b6_out);
        m->b5 = value;
        break;
    case 0xB6:
        m->b6_out = value;
        break;
    case 0xB7:
        m->b7 = value;
        break;
    case 0xBF:
        m->bf = value;
        m->regs[0x1F] = value;
        break;
    default:
        break;
    }
}

void rl_ep_key(rl_ep *m, unsigned key, bool down)
{
    if (key >= RL_EP_KEY_COUNT)
        return;
    uint8_t bit = (uint8_t)(1u << (key & 7u));
    if (down)
        m->keys[key >> 3] |= bit;
    else
        m->keys[key >> 3] &= (uint8_t)~bit;
}

void rl_ep_joystick(rl_ep *m, unsigned stick, uint8_t bits)
{
    if (stick < 3)
        m->joy[stick] = bits;
}

void rl_ep_tape_in(rl_ep *m, bool level, uint64_t now)
{
    rl_ep_catch_up(m, now);
    m->tape_level = level;
}

bool rl_ep_tape_motor(const rl_ep *m, unsigned deck)
{
    return deck < 2 && (m->b5 & (0x40u << deck));
}

bool rl_ep_tape_out(rl_ep *m, uint64_t now)
{
    rl_ep_catch_up(m, now);
    unsigned l, r;
    levels(m, &l, &r);
    return l != 0;
}

void rl_ep_printer_busy(rl_ep *m, bool busy)
{
    m->printer_busy = busy;
}

void rl_ep_serial_in(rl_ep *m, bool data, bool status, uint64_t now)
{
    rl_ep_catch_up(m, now);
    if (data && !(m->irq_status & RL_EP_INT_INT2))
        m->irq_status |= RL_EP_INT_INT2_LATCH;
    if (data)
        m->irq_status |= RL_EP_INT_INT2;
    else
        m->irq_status &= (uint8_t)~RL_EP_INT_INT2;
    m->serial_data = data;
    m->serial_status = status;
}

void rl_ep_set_sound(rl_ep *m, rl_ep_sound_fn fn, void *user)
{
    m->sound = fn;
    m->sound_user = user;
}

void rl_ep_set_printer(rl_ep *m, rl_ep_printer_fn fn, void *user)
{
    m->printer = fn;
    m->printer_user = user;
}

void rl_ep_insert_disk(rl_ep *m, unsigned unit, rl_floppy_image *img, uint64_t now)
{
    if (unit >= RL_EP_DRIVES)
        return;
    rl_ep_catch_up(m, now);
    uint64_t ns = rl_ep_ns(now);
    if (img)
        rl_floppy_drive_insert(&m->drives[unit], ns, img);
    else
        rl_floppy_drive_eject(&m->drives[unit], ns);
    m->changed[unit] = true;
}

void rl_ep_reset(rl_ep *m, uint64_t now)
{
    memset(m->page, 0, sizeof m->page);
    memset(m->regs, 0, sizeof m->regs);
    m->irq_status = 0;
    m->irq_enable = 0;
    m->bf = 0;
    m->b5 = 0;
    m->b6_out = 0;
    m->b7 = 0;
    memset(m->tone, 0, sizeof m->tone);
    m->noise_raw = m->noise_out = m->noise_hp = m->noise_lp = 0;
    m->poly4 = 0x0Fu;
    m->poly5 = 0x1Fu;
    m->poly7 = 0x7Fu;
    m->polyn = 0x1FFFFu;
    m->noise_div = 0;
    m->sample_ticks = 0;
    m->acc[0] = m->acc[1] = 0;
    m->buf_frames = 0;
    m->sample_cycle = now;
    m->epoch = now;
    m->cycle = now;
    m->next_tick = now + RL_EP_TICK_T;
    m->next_line = now;
    m->next_timer = now + RL_EP_KHZ_T;
    m->next_1hz = now + RL_EP_1HZ_T;
    rl_nick_reset(&m->nick);
    uint64_t ns = rl_ep_ns(now);
    rl_wd_reset(m->fdc, ns);
    exdos_latch(m, 0, ns);
}

bool rl_ep_init(rl_ep *m, rl_ep_model model, const rl_ep_rom *roms, size_t count, size_t ram_size)
{
    memset(m, 0, sizeof *m);
    m->model = model;
    m->tape_level = true;
    m->selected = -1;
    if (ram_size == 0)
        ram_size = model == RL_EP_128 ? 0x20000u : 0x10000u;
    if (ram_size < VRAM_SIZE || ram_size % RL_EP_SEGMENT || ram_size > (size_t)0xF8u * RL_EP_SEGMENT)
        return false;
    size_t ram_segs = ram_size / RL_EP_SEGMENT;
    size_t rom_segs = 0;
    for (size_t i = 0; i < count; i++) {
        size_t n = (roms[i].len + RL_EP_SEGMENT - 1u) / RL_EP_SEGMENT;
        if (!roms[i].bytes || n == 0)
            continue;
        if ((size_t)roms[i].segment + n > 256u - ram_segs)
            return false;
        rom_segs += n;
    }
    m->ram = calloc(1, ram_size);
    m->frame = calloc(RL_NICK_FRAME_W, RL_NICK_FRAME_H);
    m->rom = rom_segs ? malloc(rom_segs * RL_EP_SEGMENT) : NULL;
    m->fdc = rl_wd_new(RL_WD_WD1770, RL_EP_FDC_HZ, 0xE7D0u);
    if (!m->ram || !m->frame || (rom_segs && !m->rom) || !m->fdc) {
        rl_ep_free(m);
        return false;
    }
    m->ram_size = ram_size;
    for (size_t s = 0; s < ram_segs; s++) {
        size_t seg = 256u - ram_segs + s;
        m->seg[seg] = m->ram + s * RL_EP_SEGMENT;
        m->seg_ram[seg] = true;
    }
    size_t at = 0;
    for (size_t i = 0; i < count; i++) {
        size_t n = (roms[i].len + RL_EP_SEGMENT - 1u) / RL_EP_SEGMENT;
        if (!roms[i].bytes || n == 0)
            continue;
        uint8_t *dst = m->rom + at * RL_EP_SEGMENT;
        memset(dst, 0xFF, n * RL_EP_SEGMENT);
        memcpy(dst, roms[i].bytes, roms[i].len);
        for (size_t s = 0; s < n; s++) {
            if (m->seg[roms[i].segment + s]) {
                rl_ep_free(m);
                return false;
            }
            m->seg[roms[i].segment + s] = dst + s * RL_EP_SEGMENT;
        }
        at += n;
    }
    for (unsigned d = 0; d < RL_EP_DRIVES; d++)
        rl_floppy_drive_init(&m->drives[d], &rl_floppy_35_dd, (uint64_t)d + 1u);
    rl_nick_init(&m->nick, m->ram + ram_size - VRAM_SIZE, m->frame);
    rl_ep_reset(m, 0);
    return true;
}

void rl_ep_free(rl_ep *m)
{
    if (m->fdc) {
        rl_wd_free(m->fdc);
        for (unsigned d = 0; d < RL_EP_DRIVES; d++)
            rl_floppy_drive_free(&m->drives[d]);
    }
    free(m->ram);
    free(m->rom);
    free(m->frame);
    m->fdc = NULL;
    m->ram = m->rom = m->frame = NULL;
}

bool rl_ep_render(const rl_ep *m, uint8_t *rgb, size_t stride, size_t len)
{
    if (stride < RL_NICK_FRAME_W * 3u || len < stride * (RL_NICK_FRAME_H - 1u) + RL_NICK_FRAME_W * 3u)
        return false;
    for (unsigned y = 0; y < RL_NICK_FRAME_H; y++) {
        uint8_t *row = rgb + (size_t)y * stride;
        const uint8_t *src = m->frame + (size_t)y * RL_NICK_FRAME_W;
        for (unsigned x = 0; x < RL_NICK_FRAME_W; x++)
            rl_nick_colour(src[x], row + x * 3u);
    }
    return true;
}

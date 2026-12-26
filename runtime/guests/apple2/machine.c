/**
 * @file machine.c
 * @brief The Apple II family machine (machine.h): the page tables behind the
 * CPU window, the soft switches and the devices on them.
 */
#include "machine.h"

#include <string.h>

#define AUDIO_AMPLITUDE 8000

static bool is_e(const a2_machine *m) { return m->cfg.model >= A2_IIE; }

static uint8_t floating(const a2_machine *m, uint64_t now)
{
    return m->float_bus ? m->float_bus(m->float_user, now) : 0;
}

static bool aux_has(const a2_machine *m, uint16_t addr)
{
    return m->cfg.aux && (m->cfg.auxcard == A2_AUXCARD_EXTENDED_64K || (addr >= 0x400u && addr < 0x800u));
}

static uint8_t *ram_ptr(a2_machine *m, bool aux, uint16_t addr)
{
    return (aux && aux_has(m, addr)) ? &m->s.aux[addr] : &m->s.ram[addr];
}

static uint16_t rom_base(const a2_machine *m) { return m->cfg.rom_len == 0x3000u ? 0xD000u : 0xC000u; }

static const uint8_t *rom_ptr(const a2_machine *m, uint16_t addr, uint32_t *off)
{
    if (!m->cfg.rom || addr < rom_base(m))
        return NULL;
    uint32_t o = (uint32_t)(addr - rom_base(m));
    if (m->cfg.rom_len == 0x8000u && m->s.rombank)
        o += 0x4000u;
    *off = o;
    return m->cfg.rom + o;
}

static bool in_vbl_line(uint64_t now) { return (now % A2_FRAME_CYCLES) / A2_LINE_CYCLES >= A2_FIRST_VBL_LINE; }

bool a2_in_vbl(uint64_t now) { return in_vbl_line(now); }

static a2_page rom_page(const a2_machine *m, unsigned p)
{
    a2_page pg = {A2_SRC_ROM, 0, NULL, NULL, false};
    pg.rd = rom_ptr(m, (uint16_t)(p << A2_PAGE_SHIFT), &pg.off);
    if (!pg.rd)
        pg.src = A2_SRC_NONE;
    return pg;
}

static a2_page cx_page(const a2_machine *m, unsigned p)
{
    const a2_state *s = &m->s;
    a2_page pg = {A2_SRC_NONE, 0, NULL, NULL, false};
    if (m->cfg.model == A2_IIC)
        return rom_page(m, p);
    bool e = is_e(m);
    bool internal = e && s->intcxrom;
    if (e && p == 0xC3 && !s->slotc3rom)
        internal = true;
    if (e && p >= 0xC8 && s->intc8rom)
        internal = true;
    if (internal)
        return rom_page(m, p);
    if (p < 0xC8) {
        const a2_card *c = &m->card[p - 0xC0];
        if (c->rom) {
            pg.src = A2_SRC_SLOT;
            pg.off = (uint32_t)(p - 0xC0) << 16;
            pg.rd = c->rom;
        }
        return pg;
    }
    if (s->exp_slot && m->card[s->exp_slot].xrom) {
        pg.src = A2_SRC_EXP;
        pg.off = (uint32_t)s->exp_slot << 16 | (uint32_t)(p - 0xC8) << A2_PAGE_SHIFT;
        pg.rd = m->card[s->exp_slot].xrom + ((p - 0xC8) << A2_PAGE_SHIFT);
    }
    return pg;
}

static a2_page high_page(a2_machine *m, unsigned p)
{
    const a2_state *s = &m->s;
    uint16_t addr = (uint16_t)(p << A2_PAGE_SHIFT);
    a2_page pg = rom_page(m, p);
    if (!m->cfg.lang_card)
        return pg;
    bool aux = is_e(m) && s->altzp && aux_has(m, addr);
    uint8_t *store = (p < 0xE0 && !s->lc_bank1) ? &m->s.d2[aux ? 1 : 0][addr - 0xD000u] : ram_ptr(m, aux, addr);
    uint8_t src = aux ? A2_SRC_AUX : A2_SRC_MAIN;
    if (p < 0xE0 && !s->lc_bank1)
        src = aux ? A2_SRC_AUX_D2 : A2_SRC_MAIN_D2;
    if (s->lc_read) {
        pg.src = src;
        pg.off = p < 0xE0 && !s->lc_bank1 ? (uint32_t)(addr - 0xD000u) : addr;
        pg.rd = store;
    }
    if (s->lc_write)
        pg.wr = store;
    pg.direct = pg.rd && pg.rd == pg.wr;
    return pg;
}

static a2_page page_of(a2_machine *m, unsigned p)
{
    const a2_state *s = &m->s;
    uint16_t addr = (uint16_t)(p << A2_PAGE_SHIFT);
    a2_page pg = {A2_SRC_NONE, 0, NULL, NULL, false};
    bool e = is_e(m);
    if (p < 2) {
        bool aux = e && s->altzp && aux_has(m, addr);
        pg.src = aux ? A2_SRC_AUX : A2_SRC_MAIN;
        pg.off = addr;
        pg.rd = pg.wr = ram_ptr(m, aux, addr);
        pg.direct = true;
        return pg;
    }
    if (p < 0xC0) {
        bool rdaux = e && s->ramrd, wraux = e && s->ramwrt;
        if (e && s->store80 && ((p >= 4 && p < 8) || (s->hires && p >= 0x20 && p < 0x40)))
            rdaux = wraux = s->page2;
        rdaux = rdaux && aux_has(m, addr);
        wraux = wraux && aux_has(m, addr);
        pg.src = rdaux ? A2_SRC_AUX : A2_SRC_MAIN;
        pg.off = addr;
        pg.rd = ram_ptr(m, rdaux, addr);
        pg.wr = ram_ptr(m, wraux, addr);
        pg.direct = rdaux == wraux;
        return pg;
    }
    if (p == 0xC0) {
        pg.src = A2_SRC_IO;
        return pg;
    }
    if (p < 0xD0)
        return cx_page(m, p);
    return high_page(m, p);
}

static bool same_page(const a2_page *a, const a2_page *b)
{
    return a->src == b->src && a->off == b->off && a->rd == b->rd && a->wr == b->wr && a->direct == b->direct;
}

static void remap(a2_machine *m)
{
    a2_page np[A2_PAGES];
    for (unsigned p = 0; p < A2_PAGES; p++)
        np[p] = page_of(m, p);
    for (unsigned p = 0; p < A2_PAGES; p++)
        if (!same_page(&np[p], &m->page[p]) && m->page[p].direct && m->page[p].wr)
            memcpy(m->page[p].wr, &m->win[p << A2_PAGE_SHIFT], 1u << A2_PAGE_SHIFT);
    for (unsigned p = 0; p < A2_PAGES; p++) {
        if (same_page(&np[p], &m->page[p]))
            continue;
        uint8_t *w = &m->win[p << A2_PAGE_SHIFT];
        if (np[p].rd)
            memcpy(w, np[p].rd, 1u << A2_PAGE_SHIFT);
        else
            memset(w, 0, 1u << A2_PAGE_SHIFT);
        m->page[p] = np[p];
        m->map_gen++;
    }
}

static void invalidate(a2_machine *m)
{
    for (unsigned p = 0; p < A2_PAGES; p++)
        m->page[p] = (a2_page){0xFF, 0, NULL, NULL, false};
    remap(m);
}

void a2_flush(a2_machine *m)
{
    for (unsigned p = 0; p < A2_PAGES; p++)
        if (m->page[p].direct && m->page[p].wr)
            memcpy(m->page[p].wr, &m->win[p << A2_PAGE_SHIFT], 1u << A2_PAGE_SHIFT);
}

void a2_reset_hold(a2_machine *m, bool held)
{
    if (held) {
        bool text = m->s.text, mixed = m->s.mixed;
        a2_reset(m);
        m->s.text = text;
        m->s.mixed = mixed;
    }
    m->s.reset_held = held;
}

void a2_reset(a2_machine *m)
{
    a2_state *s = &m->s;
    s->store80 = s->ramrd = s->ramwrt = s->intcxrom = s->altzp = s->slotc3rom = s->col80 = s->altcharset = false;
    s->text = true;
    s->mixed = s->page2 = s->hires = s->dhires = false;
    s->ioudis = m->cfg.model == A2_IIC;
    memset(s->an, 0, sizeof s->an);
    s->an[3] = is_e(m);
    s->lc_read = s->lc_write = s->lc_prewrite = false;
    s->lc_bank1 = false;
    s->intc8rom = false;
    s->exp_slot = 0;
    s->rombank = false;
    s->paddle_armed = false;
    for (unsigned i = 1; i < A2_SLOTS; i++)
        if (m->card[i].reset)
            m->card[i].reset(m->card[i].user);
    remap(m);
}

int a2_init(a2_machine *m, const a2_config *cfg, uint8_t *win)
{
    size_t n = cfg->rom_len;
    if (!win)
        return -1;
    switch (cfg->model) {
    case A2_II:
    case A2_IIPLUS:
        if (n && n != 0x3000u && n != 0x4000u)
            return -1;
        break;
    case A2_IIE:
    case A2_IIE_ENH:
        if (n && n != 0x4000u)
            return -1;
        break;
    case A2_IIC:
        if (n && n != 0x4000u && n != 0x8000u)
            return -1;
        break;
    default:
        return -1;
    }
    if (n && !cfg->rom)
        return -1;
    memset(m, 0, sizeof *m);
    m->cfg = *cfg;
    if (cfg->model == A2_IIC)
        m->cfg.auxcard = A2_AUXCARD_EXTENDED_64K;
    else if (cfg->model < A2_IIE)
        m->cfg.auxcard = A2_AUXCARD_NONE;
    else if (cfg->auxcard == A2_AUXCARD_DEFAULT)
        m->cfg.auxcard = cfg->aux ? A2_AUXCARD_EXTENDED_64K : A2_AUXCARD_NONE;
    m->cfg.aux = m->cfg.auxcard != A2_AUXCARD_NONE;
    if (cfg->model >= A2_IIE)
        m->cfg.lang_card = true;
    m->win = win;
    a2_reset(m);
    invalidate(m);
    return 0;
}

int a2_set_card(a2_machine *m, unsigned slot, const a2_card *card)
{
    if (slot < 1 || slot >= A2_SLOTS || m->cfg.model == A2_IIC)
        return -1;
    m->card[slot] = card ? *card : (a2_card){0};
    if (m->s.exp_slot == slot && !(card && card->xrom))
        m->s.exp_slot = 0;
    remap(m);
    return 0;
}

void a2_set_float_bus(a2_machine *m, uint8_t (*fn)(void *user, uint64_t now), void *user)
{
    m->float_bus = fn;
    m->float_user = user;
}

static void log_toggle(uint64_t *log, uint32_t *head, uint32_t *count, bool *base, uint64_t now)
{
    if (*count == A2_TOGGLES) {
        *head = (*head + 1u) % A2_TOGGLES;
        *base = !*base;
        (*count)--;
    }
    log[(*head + *count) % A2_TOGGLES] = now;
    (*count)++;
}

static void lc_access(a2_machine *m, unsigned r, bool write)
{
    a2_state *s = &m->s;
    unsigned sel = r & 3u;
    s->lc_bank1 = (r & 8u) != 0;
    s->lc_read = sel == 0 || sel == 3;
    if (sel & 1u) {
        if (write) {
            s->lc_prewrite = false;
        } else {
            if (s->lc_prewrite)
                s->lc_write = true;
            s->lc_prewrite = true;
        }
    } else {
        s->lc_write = false;
        s->lc_prewrite = false;
    }
    remap(m);
}

static void mmu_write(a2_machine *m, unsigned r)
{
    a2_state *s = &m->s;
    bool v = r & 1u;
    switch (r >> 1) {
    case 0: s->store80 = v; break;
    case 1: s->ramrd = v; break;
    case 2: s->ramwrt = v; break;
    case 3: s->intcxrom = v; break;
    case 4: s->altzp = v; break;
    case 5: s->slotc3rom = v; break;
    case 6: s->col80 = v; break;
    default: s->altcharset = v; break;
    }
    remap(m);
}

static void video_switch(a2_machine *m, unsigned r)
{
    a2_state *s = &m->s;
    bool v = r & 1u;
    switch ((r >> 1) & 7u) {
    case 0: s->text = v; break;
    case 1: s->mixed = v; break;
    case 2: s->page2 = v; remap(m); break;
    case 3: s->hires = v; remap(m); break;
    default: {
        unsigned an = (r >> 1) & 3u;
        if (is_e(m) && s->ioudis) {
            if (an == 3)
                s->dhires = !v;
        } else {
            s->an[an] = v;
        }
        break;
    }
    }
}

static uint8_t status_byte(const a2_machine *m, bool bit, uint64_t now)
{
    return (uint8_t)((bit ? 0x80u : 0u) | (floating(m, now) & 0x7Fu));
}

static uint8_t status_read(a2_machine *m, unsigned r, uint64_t now)
{
    const a2_state *s = &m->s;
    bool b = false;
    switch (r) {
    case 0x11: b = !s->lc_bank1; break;
    case 0x12: b = s->lc_read; break;
    case 0x13: b = s->ramrd; break;
    case 0x14: b = s->ramwrt; break;
    case 0x15: b = s->intcxrom; break;
    case 0x16: b = s->altzp; break;
    case 0x17: b = s->slotc3rom; break;
    case 0x18: b = s->store80; break;
    case 0x19: b = !in_vbl_line(now); break;
    case 0x1A: b = s->text; break;
    case 0x1B: b = s->mixed; break;
    case 0x1C: b = s->page2; break;
    case 0x1D: b = s->hires; break;
    case 0x1E: b = s->altcharset; break;
    default: b = s->col80; break;
    }
    return status_byte(m, b, now);
}

static uint8_t game_read(a2_machine *m, unsigned r, uint64_t now)
{
    const a2_state *s = &m->s;
    unsigned k = r & 7u;
    bool b;
    if (k == 0) {
        b = s->cass_in;
    } else if (k < 4) {
        b = (s->buttons >> (k - 1u)) & 1u;
    } else {
        uint32_t t = ((uint32_t)s->paddle[k - 4u] * A2_PADDLE_FULL + 127u) / 255u;
        b = s->paddle_armed && now - s->paddle_start < t;
    }
    return status_byte(m, b, now);
}

static uint8_t io(a2_machine *m, uint16_t addr, bool write, uint8_t v, uint64_t now)
{
    a2_state *s = &m->s;
    unsigned r = addr & 0xFFu;
    bool e = is_e(m);
    uint8_t fb = floating(m, now);
    switch (r >> 4) {
    case 0:
        if (write) {
            if (e)
                mmu_write(m, r);
            return fb;
        }
        return s->latch;
    case 1:
        if (r == 0x10 || !e) {
            uint8_t out = e ? (uint8_t)((s->any_key ? 0x80u : 0u) | (s->latch & 0x7Fu)) : fb;
            s->latch &= 0x7Fu;
            return out;
        }
        return write ? fb : status_read(m, r, now);
    case 2:
        if (m->cfg.model == A2_IIC && r == 0x28) {
            s->rombank = !s->rombank;
            remap(m);
        } else if (m->cfg.model != A2_IIC) {
            s->cass_level = !s->cass_level;
            bool base = s->cass_level;
            log_toggle(s->cass, &s->cass_head, &s->cass_count, &base, now);
        }
        return fb;
    case 3: {
        bool base = s->spk_base;
        log_toggle(s->spk, &s->spk_head, &s->spk_count, &base, now);
        s->spk_base = base;
        return fb;
    }
    case 5:
        video_switch(m, r);
        return fb;
    case 6:
        return write ? fb : game_read(m, r, now);
    case 7:
        if (e && r == 0x7E) {
            if (write)
                s->ioudis = true;
            else
                return status_byte(m, s->ioudis, now);
        } else if (e && r == 0x7F) {
            if (write)
                s->ioudis = false;
            else
                return status_byte(m, s->dhires, now);
        } else {
            s->paddle_start = now;
            s->paddle_armed = true;
        }
        return fb;
    case 4:
        return fb;
    default: {
        unsigned slot = (r - 0x80u) >> 4;
        unsigned reg = r & 15u;
        if (slot == 0) {
            if (m->cfg.lang_card)
                lc_access(m, reg, write);
            return fb;
        }
        const a2_card *c = &m->card[slot];
        if (m->cfg.model == A2_IIC)
            return fb;
        if (write) {
            if (c->io_write)
                c->io_write(c->user, reg, v, now);
            return fb;
        }
        return c->io_read ? c->io_read(c->user, reg, now) : fb;
    }
    }
}

static uint8_t cx_access(a2_machine *m, uint16_t addr, uint64_t now)
{
    a2_state *s = &m->s;
    unsigned p = addr >> A2_PAGE_SHIFT;
    uint8_t v = m->page[p].rd ? m->win[addr] : floating(m, now);
    if (m->cfg.model == A2_IIC)
        return v;
    bool e = is_e(m);
    bool changed = false;
    if (addr == 0xCFFFu) {
        changed = s->intc8rom || s->exp_slot;
        s->intc8rom = false;
        s->exp_slot = 0;
    } else if (p < 0xC8) {
        unsigned n = p - 0xC0;
        if (e && n == 3 && !s->slotc3rom) {
            changed = !s->intc8rom;
            s->intc8rom = true;
        } else if (!(e && s->intcxrom) && m->card[n].xrom && s->exp_slot != n) {
            s->exp_slot = (uint8_t)n;
            changed = true;
        }
    }
    if (changed)
        remap(m);
    return v;
}

uint8_t a2_read(a2_machine *m, uint16_t addr, uint64_t now)
{
    unsigned p = addr >> A2_PAGE_SHIFT;
    a2_catch_up(m, now);
    m->s.now = now;
    if (p == 0xC0)
        return io(m, addr, false, 0, now);
    if (p > 0xC0 && p < 0xD0)
        return cx_access(m, addr, now);
    return m->page[p].rd ? m->win[addr] : floating(m, now);
}

void a2_write(a2_machine *m, uint16_t addr, uint8_t v, uint64_t now)
{
    unsigned p = addr >> A2_PAGE_SHIFT;
    a2_catch_up(m, now);
    m->s.now = now;
    if (p == 0xC0) {
        io(m, addr, true, v, now);
        return;
    }
    if (p < 0xD0 && p > 0xC0) {
        cx_access(m, addr, now);
        return;
    }
    const a2_page *pg = &m->page[p];
    if (pg->direct)
        m->win[addr] = v;
    else if (pg->wr)
        pg->wr[addr & 0xFFu] = v;
}

uint8_t a2_peek(const a2_machine *m, uint16_t addr)
{
    unsigned p = addr >> A2_PAGE_SHIFT;
    if (p == 0xC0 || !m->page[p].rd)
        return 0;
    return m->win[addr];
}

a2_source a2_code_source(const a2_machine *m, uint16_t addr, uint32_t *off)
{
    const a2_page *pg = &m->page[addr >> A2_PAGE_SHIFT];
    *off = pg->off + (addr & 0xFFu);
    return (a2_source)pg->src;
}

bool a2_irq(const a2_machine *m)
{
    for (unsigned i = 1; i < A2_SLOTS; i++)
        if (m->card[i].irq && m->card[i].irq(m->card[i].user))
            return true;
    return false;
}

void a2_catch_up(a2_machine *m, uint64_t now)
{
    for (unsigned i = 1; i < A2_SLOTS; i++)
        if (m->card[i].catch_up)
            m->card[i].catch_up(m->card[i].user, now);
}

uint64_t a2_next_event(const a2_machine *m, uint64_t now)
{
    uint64_t next = UINT64_MAX;
    for (unsigned i = 1; i < A2_SLOTS; i++) {
        if (!m->card[i].next_event)
            continue;
        uint64_t t = m->card[i].next_event(m->card[i].user, now);
        if (t < next)
            next = t;
    }
    return next;
}

void a2_load_ram(a2_machine *m, bool aux, uint16_t addr, const uint8_t *data, size_t len)
{
    a2_flush(m);
    if ((size_t)addr + len > 0x10000u)
        len = 0x10000u - addr;
    for (size_t i = 0; i < len; i++) {
        uint16_t a = (uint16_t)(addr + i);
        if (aux && aux_has(m, a))
            m->s.aux[a] = data[i];
        else if (!aux || !m->cfg.aux)
            m->s.ram[a] = data[i];
    }
    invalidate(m);
}

void a2_key_press(a2_machine *m, uint8_t key)
{
    key &= 0x7Fu;
    if (m->cfg.model <= A2_IIPLUS && key >= 'a' && key <= 'z')
        key = (uint8_t)(key - 32u);
    m->s.latch = (uint8_t)(key | 0x80u);
    m->s.any_key = true;
}

void a2_key_release(a2_machine *m) { m->s.any_key = false; }

void a2_set_button(a2_machine *m, unsigned n, bool held)
{
    if (n > 2)
        return;
    m->s.buttons = (uint8_t)((m->s.buttons & ~(1u << n)) | (held ? 1u << n : 0u));
}

void a2_set_paddle(a2_machine *m, unsigned n, uint8_t value)
{
    if (n < 4)
        m->s.paddle[n] = value;
}

void a2_set_cassette_in(a2_machine *m, bool level) { m->s.cass_in = level; }

static uint64_t sample_start(const a2_machine *m, uint64_t k)
{
    return k * A2_CLOCK_HZ / m->cfg.audio_rate;
}

size_t a2_audio_take(a2_machine *m, uint64_t now, int16_t *out, size_t max)
{
    a2_state *s = &m->s;
    size_t n = 0;
    if (!m->cfg.audio_rate)
        return 0;
    while (n < max) {
        uint64_t a = sample_start(m, s->aud_samples), b = sample_start(m, s->aud_samples + 1);
        if (b > now)
            break;
        uint64_t pos = a;
        bool lvl = s->spk_base;
        int64_t acc = 0;
        while (s->spk_count && s->spk[s->spk_head] < b) {
            uint64_t t = s->spk[s->spk_head];
            if (t < pos)
                t = pos;
            acc += (lvl ? 1 : -1) * (int64_t)(t - pos);
            pos = t;
            lvl = !lvl;
            s->spk_head = (s->spk_head + 1u) % A2_TOGGLES;
            s->spk_count--;
        }
        s->spk_base = lvl;
        acc += (lvl ? 1 : -1) * (int64_t)(b - pos);
        out[n++] = (int16_t)(acc * AUDIO_AMPLITUDE / (int64_t)(b - a));
        s->aud_samples++;
    }
    return n;
}

size_t a2_cassette_take(a2_machine *m, uint64_t *out, size_t max)
{
    a2_state *s = &m->s;
    size_t n = 0;
    while (n < max && s->cass_count) {
        out[n++] = s->cass[s->cass_head];
        s->cass_head = (s->cass_head + 1u) % A2_TOGGLES;
        s->cass_count--;
    }
    return n;
}

void a2_save(a2_machine *m, a2_state *out)
{
    a2_flush(m);
    memcpy(out, &m->s, sizeof *out);
}

void a2_restore(a2_machine *m, const a2_state *in)
{
    memcpy(&m->s, in, sizeof m->s);
    invalidate(m);
}

/**
 * @file sam.c
 * @brief SAM Coupe ASIC: paging, ports, interrupts, contention, keyboard,
 * sound and floppy wiring.
 */
#include "sam.h"
#include "video.h"

#include <stdlib.h>
#include <string.h>

static uint8_t *ram_page(const rl_sam *m, unsigned page)
{
    return m->ram + (size_t)(page & (unsigned)(m->ram_pages - 1u)) * RL_SAM_PAGE;
}

static uint8_t *ext_page(const rl_sam *m, unsigned page)
{
    if (page >= m->ext_pages)
        return NULL;
    return m->ext + (size_t)page * RL_SAM_PAGE;
}

typedef enum { SRC_NONE, SRC_ROM, SRC_RAM, SRC_EXT } src_kind;

static src_kind map(const rl_sam *m, uint16_t addr, const uint8_t **base)
{
    unsigned section = addr >> 14;
    *base = NULL;
    switch (section) {
    case 0:
        if (!(m->lmpr & RL_SAM_LMPR_RAM0)) {
            *base = m->have_rom ? m->rom : NULL;
            return SRC_ROM;
        }
        *base = ram_page(m, m->lmpr & 0x1Fu);
        return SRC_RAM;
    case 1:
        *base = ram_page(m, (m->lmpr + 1u) & 0x1Fu);
        return SRC_RAM;
    case 2:
        if (m->hmpr & RL_SAM_HMPR_MCNTRL) {
            *base = ext_page(m, m->lepr);
            return SRC_EXT;
        }
        *base = ram_page(m, m->hmpr & 0x1Fu);
        return SRC_RAM;
    default:
        if (m->lmpr & RL_SAM_LMPR_ROM1) {
            *base = m->have_rom ? m->rom + RL_SAM_PAGE : NULL;
            return SRC_ROM;
        }
        if (m->hmpr & RL_SAM_HMPR_MCNTRL) {
            *base = ext_page(m, m->hepr);
            return SRC_EXT;
        }
        *base = ram_page(m, (m->hmpr + 1u) & 0x1Fu);
        return SRC_RAM;
    }
}

uint64_t rl_sam_ns(uint64_t cycle)
{
    return cycle / 3u * 500u + cycle % 3u * 500u / 3u;
}

uint64_t rl_sam_cycle_at(uint64_t ns)
{
    return ns / 500u * 3u + (ns % 500u * 3u + 499u) / 500u;
}

void rl_sam_beam(uint64_t now, unsigned *line, unsigned *t)
{
    uint64_t f = now % RL_SAM_FRAME_T;
    *line = (unsigned)(f / RL_SAM_LINE_T);
    *t = (unsigned)(f % RL_SAM_LINE_T);
}

static bool screen_on(const rl_sam *m)
{
    unsigned mode = (m->vmpr >> 5) & 3u;
    return !(mode >= 2 && (m->border & RL_SAM_BORDER_SOFF));
}

static bool contended_slot(const rl_sam *m, uint64_t now)
{
    if (!screen_on(m))
        return false;
    unsigned line, t;
    rl_sam_beam(now, &line, &t);
    bool screen = (t < RL_SAM_CONTEND_END && line < RL_SAM_SCREEN_LINES) ||
                  (t >= RL_SAM_CONTEND_START && (line == RL_SAM_LINES - 1u || line + 1u < RL_SAM_SCREEN_LINES));
    if (screen)
        return true;
    if ((m->vmpr >> 5) & 3u)
        return false;
    return !(((t + RL_SAM_CONTEND_PHASE) % RL_SAM_LINE_T) & 0x40u);
}

unsigned rl_sam_mem_wait(const rl_sam *m, uint16_t addr, uint64_t now)
{
    const uint8_t *base;
    if (map(m, addr, &base) != SRC_RAM)
        return 0;
    unsigned mask = contended_slot(m, now) ? 7u : 3u;
    return mask - (unsigned)((now + 4u) & mask);
}

unsigned rl_sam_io_wait(const rl_sam *m, uint16_t port, uint64_t now)
{
    (void)m;
    if ((port & 0xFFu) < 0xF8u)
        return 0;
    return 7u - (unsigned)((now + 5u) & 7u);
}

uint8_t rl_sam_peek(const rl_sam *m, uint16_t addr)
{
    const uint8_t *base;
    map(m, addr, &base);
    return base ? base[addr & (RL_SAM_PAGE - 1u)] : 0xFFu;
}

uint8_t rl_sam_read(rl_sam *m, uint16_t addr, uint64_t now)
{
    m->cycle = now;
    return rl_sam_peek(m, addr);
}

void rl_sam_write(rl_sam *m, uint16_t addr, uint8_t value, uint64_t now)
{
    m->cycle = now;
    const uint8_t *base;
    src_kind k = map(m, addr, &base);
    if (k == SRC_ROM || !base)
        return;
    if (k == SRC_RAM && addr < RL_SAM_PAGE && (m->lmpr & RL_SAM_LMPR_WPRAM))
        return;
    ((uint8_t *)base)[addr & (RL_SAM_PAGE - 1u)] = value;
}

static bool pulse(uint64_t now, uint64_t at)
{
    uint64_t f = now % RL_SAM_FRAME_T;
    uint64_t d = (f + RL_SAM_FRAME_T - at) % RL_SAM_FRAME_T;
    return d < RL_SAM_INT_T;
}

static uint64_t line_event(uint8_t line)
{
    if (line == 0)
        return (uint64_t)(RL_SAM_LINES - 1u) * RL_SAM_LINE_T + RL_SAM_SCREEN_T;
    return (uint64_t)(line - 1u) * RL_SAM_LINE_T + RL_SAM_SCREEN_T;
}

static void midi_run(rl_sam *m, uint64_t now)
{
    if (m->midi_busy && now >= m->midi_done) {
        m->midi_busy = false;
        m->midi_int_from = m->midi_done;
        if (m->midi)
            m->midi(m->midi_user, m->midi_done, m->midi_byte);
    }
}

uint8_t rl_sam_status(rl_sam *m, uint64_t now)
{
    midi_run(m, now);
    uint8_t s = 0x1Fu;
    if (m->line_int < RL_SAM_SCREEN_LINES && pulse(now, line_event(m->line_int)))
        s &= (uint8_t)~RL_SAM_STATUS_LINE;
    if (pulse(now, RL_SAM_FRAME_INT_AT))
        s &= (uint8_t)~RL_SAM_STATUS_FRAME;
    if (m->midi_int_from != UINT64_MAX && now >= m->midi_int_from && now - m->midi_int_from < RL_SAM_INT_T)
        s &= (uint8_t)~RL_SAM_STATUS_MIDIOUT;
    if (m->midi_in_from != UINT64_MAX && now >= m->midi_in_from && now - m->midi_in_from < RL_SAM_INT_T)
        s &= (uint8_t)~RL_SAM_STATUS_MIDIIN;
    return s;
}

bool rl_sam_int(rl_sam *m, uint64_t now)
{
    return rl_sam_status(m, now) != 0x1Fu;
}

static uint64_t next_edge(uint64_t now, uint64_t at)
{
    uint64_t f = now % RL_SAM_FRAME_T, start = now - f;
    uint64_t best = UINT64_MAX;
    for (unsigned k = 0; k < 3; k++) {
        uint64_t frame = start + (uint64_t)k * RL_SAM_FRAME_T;
        uint64_t a = frame + at, b = frame + at + RL_SAM_INT_T;
        if (a > now && a < best)
            best = a;
        if (b > now && b < best)
            best = b;
        if (frame >= RL_SAM_FRAME_T) {
            uint64_t c = frame - RL_SAM_FRAME_T + at + RL_SAM_INT_T;
            if (c > now && c < best)
                best = c;
        }
    }
    return best;
}

uint64_t rl_sam_next_event(rl_sam *m, uint64_t now)
{
    rl_sam_catch_up(m, now);
    uint64_t best = next_edge(now, RL_SAM_FRAME_INT_AT);
    if (m->line_int < RL_SAM_SCREEN_LINES) {
        uint64_t e = next_edge(now, line_event(m->line_int));
        if (e < best)
            best = e;
    }
    if (m->midi_busy && m->midi_done > now && m->midi_done < best)
        best = m->midi_done;
    if (m->midi_int_from != UINT64_MAX) {
        uint64_t e = m->midi_int_from + RL_SAM_INT_T;
        if (e > now && e < best)
            best = e;
    }
    if (m->midi_in_from != UINT64_MAX) {
        uint64_t e = m->midi_in_from + RL_SAM_INT_T;
        if (e > now && e < best)
            best = e;
    }
    uint64_t ns = rl_sam_ns(now);
    for (unsigned i = 0; i < RL_SAM_DRIVES; i++) {
        uint64_t w = rl_wd_next_event(m->fdc[i], ns);
        if (w != UINT64_MAX) {
            uint64_t c = rl_sam_cycle_at(w);
            if (c <= now)
                c = now + 1u;
            if (c < best)
                best = c;
        }
    }
    return best;
}

void rl_sam_catch_up(rl_sam *m, uint64_t now)
{
    midi_run(m, now);
    int16_t buf[2 * 256];
    while (m->saa_cycle + RL_SAM_SAMPLE_T <= now) {
        uint64_t n = (now - m->saa_cycle) / RL_SAM_SAMPLE_T;
        if (n > 256u)
            n = 256u;
        rl_saa1099_generate(&m->saa, buf, (size_t)n);
        if (m->sound)
            m->sound(m->sound_user, m->saa_cycle, buf, (size_t)n);
        m->saa_cycle += n * RL_SAM_SAMPLE_T;
    }
    uint64_t ns = rl_sam_ns(now);
    for (unsigned i = 0; i < RL_SAM_DRIVES; i++)
        rl_wd_run(m->fdc[i], ns);
    if (now > m->cycle)
        m->cycle = now;
}

static uint8_t key_rows(const rl_sam *m, uint8_t high, unsigned *rdmsel)
{
    uint8_t pressed = 0;
    *rdmsel = 0;
    if (high == 0xFFu) {
        *rdmsel = 1;
        return m->keys[8];
    }
    for (unsigned r = 0; r < 8; r++) {
        if (high & (1u << r))
            continue;
        uint8_t k = m->keys[r];
        if (r == 4)
            k |= m->joy[0];
        if (r == 3)
            k |= m->joy[1];
        pressed |= k;
    }
    return pressed;
}

static rl_wd *fdc_for(rl_sam *m, uint8_t low, unsigned *unit)
{
    if (low >= 0xE0u && low <= 0xE7u)
        *unit = 0;
    else if (low >= 0xF0u && low <= 0xF7u)
        *unit = 1;
    else
        return NULL;
    return m->fdc[*unit];
}

static void fdc_side(rl_sam *m, unsigned unit, uint8_t low, uint64_t ns)
{
    unsigned side = (low >> 2) & 1u;
    if (m->fdc_side[unit] != side) {
        m->fdc_side[unit] = (uint8_t)side;
        rl_floppy_ss_w(&m->drives[unit], ns, side);
        rl_wd_set_side(m->fdc[unit], ns, side);
    }
}

uint8_t rl_sam_in(rl_sam *m, uint16_t port, uint64_t now)
{
    m->cycle = now;
    uint8_t low = (uint8_t)port, high = (uint8_t)(port >> 8);
    unsigned unit, rdmsel;
    rl_wd *fdc = fdc_for(m, low, &unit);
    if (fdc) {
        uint64_t ns = rl_sam_ns(now);
        fdc_side(m, unit, low, ns);
        return rl_wd_read(fdc, ns, low & 3u);
    }
    switch (low) {
    case 0xF8: {
        midi_run(m, now);
        unsigned line, t;
        rl_sam_beam(now, &line, &t);
        if (screen_on(m)) {
            unsigned next = t < RL_SAM_SCREEN_T ? line : line + 1u;
            m->hpen = (uint8_t)(next < RL_SAM_SCREEN_LINES ? next : RL_SAM_SCREEN_LINES);
            if (line < RL_SAM_SCREEN_LINES && t < RL_SAM_SCREEN_T) {
                m->lpen = (uint8_t)(t & 0xFCu);
                m->lpen_bcd1 = rl_sam_cell_bcd1(m, line, t >> 3);
            } else {
                m->lpen = 0;
                m->lpen_bcd1 = m->border & 1u;
            }
        } else {
            m->lpen_bcd1 = m->border & 1u;
        }
        if (high & 1u)
            return m->hpen;
        return (uint8_t)(m->lpen | m->lpen_bcd1 | (m->midi_busy ? 2u : 0u));
    }
    case 0xF9: {
        uint8_t k = key_rows(m, high, &rdmsel);
        uint8_t hi = rdmsel ? 0xE0u : (uint8_t)(~k & 0xE0u);
        return (uint8_t)(hi | rl_sam_status(m, now));
    }
    case 0xFA:
        return m->lmpr;
    case 0xFB:
        return m->hmpr;
    case 0xFC:
        return (uint8_t)(0x80u | (m->vmpr & 0x7Fu));
    case 0xFD:
        return m->midi_in;
    case 0xFE: {
        uint8_t k = key_rows(m, high, &rdmsel);
        return (uint8_t)((~k & 0x1Fu) | RL_SAM_KEY_EAR | (m->border & RL_SAM_BORDER_SOFF));
    }
    default:
        return 0xFFu;
    }
}

void rl_sam_out(rl_sam *m, uint16_t port, uint8_t value, uint64_t now)
{
    m->cycle = now;
    uint8_t low = (uint8_t)port, high = (uint8_t)(port >> 8);
    unsigned unit;
    rl_wd *fdc = fdc_for(m, low, &unit);
    if (fdc) {
        uint64_t ns = rl_sam_ns(now);
        fdc_side(m, unit, low, ns);
        rl_wd_write(fdc, ns, low & 3u, value);
        return;
    }
    switch (low) {
    case 0x80:
        m->lepr = value;
        break;
    case 0x81:
        m->hepr = value;
        break;
    case 0xF8:
        m->clut[high & 0x0Fu] = value & 0x7Fu;
        break;
    case 0xF9:
        m->line_int = value;
        break;
    case 0xFA:
        m->lmpr = value;
        break;
    case 0xFB:
        m->hmpr = value;
        break;
    case 0xFC:
        m->vmpr = value;
        break;
    case 0xFD:
        midi_run(m, now);
        m->midi_byte = value;
        m->midi_busy = true;
        m->midi_done = now + RL_SAM_MIDI_T;
        break;
    case 0xFE: {
        uint8_t old = m->border;
        m->border = value;
        if ((old ^ value) & RL_SAM_BORDER_BEEP) {
            if (m->beeper)
                m->beeper(m->beeper_user, now, (value & RL_SAM_BORDER_BEEP) ? 1 : 0);
        }
        break;
    }
    case 0xFF:
        rl_sam_catch_up(m, now);
        if (high & 1u)
            rl_saa1099_control_w(&m->saa, value);
        else
            rl_saa1099_data_w(&m->saa, value);
        break;
    default:
        break;
    }
}

void rl_sam_key(rl_sam *m, unsigned key, bool down)
{
    if (key >= RL_SAM_KEY_COUNT)
        return;
    uint8_t bit = (uint8_t)(1u << (key & 7u));
    if (down)
        m->keys[key >> 3] |= bit;
    else
        m->keys[key >> 3] &= (uint8_t)~bit;
}

void rl_sam_joystick(rl_sam *m, unsigned stick, uint8_t bits)
{
    uint8_t k = 0;
    if (stick == 0) {
        if (bits & RL_SAM_JOY_LEFT)
            k |= 0x10u;
        if (bits & RL_SAM_JOY_RIGHT)
            k |= 0x08u;
        if (bits & RL_SAM_JOY_DOWN)
            k |= 0x04u;
        if (bits & RL_SAM_JOY_UP)
            k |= 0x02u;
        if (bits & RL_SAM_JOY_FIRE)
            k |= 0x01u;
        m->joy[0] = k;
    } else if (stick == 1) {
        m->joy[1] = bits & 0x1Fu;
    }
}

void rl_sam_set_beeper(rl_sam *m, rl_sam_beeper_fn fn, void *user)
{
    m->beeper = fn;
    m->beeper_user = user;
}

void rl_sam_set_sound(rl_sam *m, rl_sam_sound_fn fn, void *user)
{
    m->sound = fn;
    m->sound_user = user;
}

void rl_sam_set_midi(rl_sam *m, rl_sam_midi_fn fn, void *user)
{
    m->midi = fn;
    m->midi_user = user;
}

void rl_sam_midi_receive(rl_sam *m, uint8_t byte, uint64_t now)
{
    m->midi_in = byte;
    m->midi_in_from = now;
}

void rl_sam_insert_disk(rl_sam *m, unsigned unit, rl_floppy_image *img, uint64_t now)
{
    if (unit >= RL_SAM_DRIVES)
        return;
    uint64_t ns = rl_sam_ns(now);
    if (img)
        rl_floppy_drive_insert(&m->drives[unit], ns, img);
    else
        rl_floppy_drive_eject(&m->drives[unit], ns);
}

void rl_sam_reset(rl_sam *m, uint64_t now)
{
    uint64_t ns = rl_sam_ns(now);
    m->lmpr = 0;
    m->hmpr = 0;
    m->vmpr = 0;
    m->lepr = 0;
    m->hepr = 0;
    m->border = 0;
    m->cycle = now;
    m->midi_busy = false;
    m->midi_int_from = UINT64_MAX;
    m->midi_in_from = UINT64_MAX;
    m->saa_cycle = now;
    for (unsigned i = 0; i < RL_SAM_DRIVES; i++) {
        rl_wd_reset(m->fdc[i], ns);
        m->fdc_side[i] = 0;
        rl_floppy_ss_w(&m->drives[i], ns, 0);
        rl_wd_set_side(m->fdc[i], ns, 0);
    }
}

bool rl_sam_init(rl_sam *m, const uint8_t *rom, size_t rom_len, size_t ram_size, size_t ext_size)
{
    memset(m, 0, sizeof *m);
    if ((ram_size != 0x40000u && ram_size != 0x80000u) || rom_len > RL_SAM_ROM_SIZE || ext_size > RL_SAM_EXT_MAX ||
        ext_size % RL_SAM_PAGE)
        return false;
    memset(m->rom, 0xFF, sizeof m->rom);
    if (rom) {
        memcpy(m->rom, rom, rom_len);
        m->have_rom = true;
    }
    m->ram = calloc(ram_size, 1);
    m->ram_pages = ram_size / RL_SAM_PAGE;
    if (ext_size) {
        m->ext = calloc(ext_size, 1);
        m->ext_pages = ext_size / RL_SAM_PAGE;
    }
    if (!m->ram || (ext_size && !m->ext)) {
        free(m->ram);
        free(m->ext);
        return false;
    }
    for (unsigned i = 0; i < RL_SAM_DRIVES; i++) {
        m->fdc[i] = rl_wd_new(RL_WD_WD1772, RL_SAM_FDC_HZ, 0x5A40u + i);
        if (!m->fdc[i]) {
            rl_sam_free(m);
            return false;
        }
        rl_floppy_drive_init(&m->drives[i], &rl_floppy_35_dd, (uint64_t)i + 1u);
        rl_wd_set_drive(m->fdc[i], 0, &m->drives[i]);
    }
    m->line_int = 0xFF;
    rl_saa1099_reset(&m->saa);
    rl_sam_reset(m, 0);
    return true;
}

void rl_sam_free(rl_sam *m)
{
    for (unsigned i = 0; i < RL_SAM_DRIVES; i++) {
        if (m->fdc[i]) {
            rl_wd_free(m->fdc[i]);
            rl_floppy_drive_free(&m->drives[i]);
            m->fdc[i] = NULL;
        }
    }
    free(m->ram);
    free(m->ext);
    m->ram = NULL;
    m->ext = NULL;
}

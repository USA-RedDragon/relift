/**
 * @file st.c
 * @brief The ST's bus, MMU, GLUE timing, interrupt wiring and save state.
 */
#include "st.h"

#include <stdlib.h>

#define NS_PER_S 1000000000u
#define PIN_GPIP 0u
#define PIN_TBI 1u
#define STATE_MAGIC 0x54534C52u
#define STATE_VERSION 4u

#define IO_BASE 0xFF8000u
#define VBL_CYCLE 64u
#define RELOAD_CYCLE 56u
#define RELOAD_LINES_BEFORE_END 3u
#define COUNTER_LAG 4u
#define NO_LINE 0xFFFFu
#define COUNTER_PER_CYCLES 4u
#define COUNTER_PER_BYTES 2u

typedef struct st_mode {
    uint16_t line_cycles, lines, de_first, de_lines, de_start, de_end, tb_at;
} st_mode;

static const st_mode modes[3] = {
    {512, 313, 63, 200, 56, 376, 400},
    {508, 263, 34, 200, 52, 372, 396},
    {224, 501, 34, 400, 0, 160, 184},
};

static const uint32_t bank_sizes[4] = {0x20000u, 0x80000u, 0x200000u, 0x200000u};

uint64_t rl_st_ns(const rl_st *m, uint64_t cycle)
{
    uint64_t hz = m->cpu_hz;
    return cycle / hz * NS_PER_S + ((cycle % hz) * NS_PER_S + hz - 1u) / hz;
}

uint64_t rl_st_cycle(const rl_st *m, uint64_t ns)
{
    uint64_t hz = m->cpu_hz;
    return ns / NS_PER_S * hz + (ns % NS_PER_S) * hz / NS_PER_S;
}

/// coverage: atarist/hardware bus.wait
unsigned rl_st_wait(uint64_t cycle)
{
    return (unsigned)((4u - (cycle & 3u)) & 3u);
}

/// coverage: atarist/hardware int.ipl
static void update_ipl(rl_st *m, uint64_t ns)
{
    unsigned level = m->mfp_irq ? 6u : m->vbl_pend ? 4u : m->hbl_pend ? 2u : 0u;
    if (level != m->ipl) {
        m->ipl = (uint8_t)level;
        if (m->hooks.irq)
            m->hooks.irq(m->hooks.user, level, ns);
    }
}

unsigned rl_st_ipl(const rl_st *m)
{
    return m->ipl;
}

static void pins_flush(rl_st *m)
{
    for (unsigned i = 1; i < m->pin_n; i++) {
        rl_st_pin p = m->pins[i];
        unsigned j = i;
        while (j > 0 && m->pins[j - 1].ns > p.ns) {
            m->pins[j] = m->pins[j - 1];
            j--;
        }
        m->pins[j] = p;
    }
    for (unsigned i = 0; i < m->pin_n; i++) {
        const rl_st_pin *p = &m->pins[i];
        if (p->kind == PIN_GPIP)
            rl_mfp_gpio_w(m->mfp, p->ns, p->pin, p->level);
        else
            rl_mfp_tbi_w(m->mfp, p->ns, p->level);
    }
    m->pin_n = 0;
}

void rl_st_pin_event(rl_st *m, uint64_t ns, unsigned kind, unsigned pin, bool level)
{
    if (kind == PIN_GPIP) {
        if (((m->gpip_pins >> pin) & 1u) == (level ? 1u : 0u))
            return;
        m->gpip_pins = (uint8_t)((m->gpip_pins & ~(1u << pin)) | (level ? 1u << pin : 0u));
    }
    if (m->pin_n == sizeof m->pins / sizeof m->pins[0])
        pins_flush(m);
    m->pins[m->pin_n].ns = ns;
    m->pins[m->pin_n].kind = (uint8_t)kind;
    m->pins[m->pin_n].pin = (uint8_t)pin;
    m->pins[m->pin_n].level = level;
    m->pin_n++;
}

static void on_mfp_irq(void *user, uint64_t ns, bool level)
{
    rl_st *m = user;
    m->mfp_irq = level;
    update_ipl(m, ns);
}

static void update_acia_pin(rl_st *m, uint64_t ns)
{
    rl_st_pin_event(m, ns, PIN_GPIP, RL_ST_GPIP_ACIA, !(m->kbd_irq || m->midi_irq));
}

static void on_kbd_irq(void *user, uint64_t ns, bool level)
{
    rl_st *m = user;
    m->kbd_irq = level;
    update_acia_pin(m, ns);
}

static void on_midi_irq(void *user, uint64_t ns, bool level)
{
    rl_st *m = user;
    m->midi_irq = level;
    update_acia_pin(m, ns);
}

static void on_kbd_tx(void *user, uint64_t ns, uint8_t byte)
{
    rl_st *m = user;
    rl_ikbd_command_byte(&m->ikbd, ns, byte);
}

static void on_midi_tx(void *user, uint64_t ns, uint8_t byte)
{
    rl_st *m = user;
    if (m->hooks.midi_out)
        m->hooks.midi_out(m->hooks.user, ns, byte);
}

static void on_drq(void *user, uint64_t ns, bool level)
{
    rl_st *m = user;
    (void)ns;
    m->dma.drq = level;
}

static void on_intrq(void *user, uint64_t ns, bool level)
{
    rl_st *m = user;
    m->fdc_intrq = level;
    rl_st_pin_event(m, ns, PIN_GPIP, RL_ST_GPIP_FDC, !level);
}

/// coverage: atarist/hardware ym.ports
static void on_ym_port(void *user, uint64_t ns, unsigned port, uint8_t pins)
{
    rl_st *m = user;
    if (m->ym_pins[port & 1u] == pins)
        return;
    m->ym_pins[port & 1u] = pins;
    if (port == 0)
        rl_st_floppy_select(m, ns, pins);
    if (m->hooks.ym_port)
        m->hooks.ym_port(m->hooks.user, ns, port, pins);
}

static unsigned mode_index(const rl_st *m)
{
    return m->cfg.mono ? 2u : (m->sync & 2u) ? 0u : 1u;
}

/// coverage: atarist/hardware glue.50hz glue.60hz glue.71hz
static void line_begin(rl_st *m, uint64_t start, uint32_t line)
{
    rl_st_glue *g = &m->glue;
    const st_mode *md = &modes[mode_index(m)];
    g->line_start = start;
    g->line = line;
    g->stage = 0;
    g->de = false;
    g->line_cycles = md->line_cycles;
    g->de_start = md->de_start;
    g->de_end = md->de_end;
    g->tb_at = md->tb_at;
    g->de_first = md->de_first;
    g->de_lines = md->de_lines;
    g->reload_line = m->cfg.mono ? NO_LINE : (uint16_t)(md->lines - RELOAD_LINES_BEFORE_END);
    if (line == 0)
        g->lines = md->lines;
}

static bool de_line(const rl_st_glue *g)
{
    uint32_t end = (uint32_t)g->de_first + g->de_lines;
    if (g->lines > RELOAD_LINES_BEFORE_END && end > g->lines - RELOAD_LINES_BEFORE_END && g->lines < 400u)
        end = g->lines - RELOAD_LINES_BEFORE_END;
    return g->line >= g->de_first && g->line < end;
}

static unsigned reload_cycle(void)
{
    return RELOAD_CYCLE;
}

static uint32_t line_bytes(const rl_st_glue *g)
{
    return (uint32_t)(g->de_end - g->de_start) / 2u;
}

static bool glue_peek(const rl_st *m, uint8_t *stage, uint64_t *cycle)
{
    const rl_st_glue *g = &m->glue;
    for (uint8_t s = g->stage; s <= 5; s++) {
        switch (s) {
        case 0:
            if (g->line == g->reload_line) {
                *stage = s;
                *cycle = g->line_start + reload_cycle();
                return true;
            }
            break;
        case 1:
            if (g->line == 0) {
                *stage = s;
                *cycle = g->line_start + VBL_CYCLE;
                return true;
            }
            break;
        case 2:
            if (de_line(g)) {
                *stage = s;
                *cycle = g->line_start + g->de_start;
                return true;
            }
            break;
        case 3:
            if (de_line(g)) {
                *stage = s;
                *cycle = g->line_start + g->de_end;
                return true;
            }
            break;
        case 4:
            if (de_line(g)) {
                *stage = s;
                *cycle = g->line_start + g->tb_at;
                return true;
            }
            break;
        default:
            *stage = s;
            *cycle = g->line_start + g->line_cycles;
            return true;
        }
    }
    return false;
}

static void render_line(rl_st *m)
{
    rl_st_glue *g = &m->glue;
    uint8_t buf[160];
    bool mono = m->cfg.mono;
    unsigned n = mono ? 80u : 160u;
    rl_shifter_line l = {.frame_start = g->line == 0, .end = g->line_start + g->line_cycles, .mode = m->shift_mode & 3u};
    if (de_line(g)) {
        for (unsigned i = 0; i < n; i++) {
            const uint8_t *p = rl_st_ram_ptr(m, (g->counter + i) & RL_ST_ADDR_MASK);
            buf[i] = p ? *p : 0xFFu;
        }
        l.data = buf;
    }
    if (mono) {
        l.row = (int)g->line - (int)g->de_first;
        l.w = g->line_start + g->de_start + COUNTER_LAG;
    } else {
        l.row = (int)g->line - ((int)g->de_first - (int)RL_SHIFTER_TOP);
        l.w = g->line_start + g->de_start + COUNTER_LAG - RL_SHIFTER_LEAD;
    }
    rl_shifter_render(&m->shifter, &l);
}

/// coverage: atarist/hardware glue.hbl glue.vbl glue.de
static void glue_event(rl_st *m, uint8_t stage, uint64_t cycle)
{
    rl_st_glue *g = &m->glue;
    uint64_t ns = rl_st_ns(m, cycle);
    switch (stage) {
    case 0:
        g->counter = m->video_base;
        g->stage = 1;
        break;
    case 1:
        g->counter = m->video_base;
        if (g->frames > 0) {
            m->vbl_pend = true;
            update_ipl(m, ns);
        }
        g->stage = 2;
        break;
    case 2:
        g->de = true;
        rl_st_pin_event(m, ns, PIN_TBI, 0, true);
        g->stage = 3;
        break;
    case 3:
        g->de = false;
        g->stage = 4;
        break;
    case 4:
        rl_st_pin_event(m, ns, PIN_TBI, 0, false);
        g->stage = 5;
        break;
    default:
        render_line(m);
        if (de_line(g))
            g->counter = (g->counter + line_bytes(g) + (uint32_t)m->line_offset * 2u) & RL_ST_ADDR_MASK;
        m->hbl_pend = true;
        update_ipl(m, ns);
        if (g->line + 1u < g->lines) {
            line_begin(m, cycle, g->line + 1u);
        } else {
            g->frames++;
            line_begin(m, cycle, 0);
        }
        break;
    }
}

static void glue_run(rl_st *m, uint64_t target)
{
    uint8_t stage;
    uint64_t c;
    while (glue_peek(m, &stage, &c) && c <= target)
        glue_event(m, stage, c);
}

static uint32_t counter_now(const rl_st *m, uint64_t cycle, uint32_t *partial)
{
    const rl_st_glue *g = &m->glue;
    uint32_t p = 0;
    if (de_line(g) && cycle >= g->line_start) {
        uint64_t d = cycle - g->line_start;
        uint64_t s = (uint64_t)g->de_start + COUNTER_LAG;
        if (d >= s) {
            uint64_t units = (d - s) / COUNTER_PER_CYCLES * COUNTER_PER_BYTES;
            uint32_t n = line_bytes(g);
            p = units > n ? n : (uint32_t)units;
        }
    }
    if (partial)
        *partial = p;
    return (g->counter + p) & RL_ST_ADDR_MASK;
}

static uint64_t glue_next_ns(const rl_st *m)
{
    uint8_t stage;
    uint64_t c;
    if (!glue_peek(m, &stage, &c))
        return UINT64_MAX;
    return rl_st_ns(m, c);
}

static uint64_t min_u64(uint64_t a, uint64_t b)
{
    return a < b ? a : b;
}

static uint64_t step_time(rl_st *m)
{
    uint64_t t = glue_next_ns(m);
    t = min_u64(t, rl_acia_next_event(m->kbd, m->now));
    t = min_u64(t, rl_acia_next_event(m->midi, m->now));
    t = min_u64(t, rl_wd_next_event(m->wd, m->now));
    t = min_u64(t, rl_ikbd_next_event(&m->ikbd, m->now));
    if (t <= m->now)
        t = m->now + 1;
    return t;
}

static void advance_to(rl_st *m, uint64_t t)
{
    rl_acia_run(m->kbd, t);
    rl_acia_run(m->midi, t);
    glue_run(m, rl_st_cycle(m, t));
    rl_ikbd_run(&m->ikbd, t, m->kbd);
    rl_st_fdc_run(m, t);
    rl_ay_catch_up(&m->ym, t);
    pins_flush(m);
    rl_mfp_run(m->mfp, t);
    m->now = t;
}

static void run_events(rl_st *m, uint64_t ns)
{
    if (ns <= m->now)
        return;
    for (;;) {
        uint64_t t = step_time(m);
        if (t > ns)
            break;
        advance_to(m, t);
    }
    m->now = ns;
}

void rl_st_run(rl_st *m, uint64_t ns)
{
    run_events(m, ns);
    advance_to(m, ns > m->now ? ns : m->now);
}

uint64_t rl_st_next_event(rl_st *m, uint64_t ns)
{
    rl_st_run(m, ns);
    uint64_t t = glue_next_ns(m);
    t = min_u64(t, rl_mfp_next_event(m->mfp, ns));
    t = min_u64(t, rl_acia_next_event(m->kbd, ns));
    t = min_u64(t, rl_acia_next_event(m->midi, ns));
    t = min_u64(t, rl_wd_next_event(m->wd, ns));
    t = min_u64(t, rl_ikbd_next_event(&m->ikbd, ns));
    return t;
}

/// coverage: atarist/hardware int.autovector
uint32_t rl_st_iack(rl_st *m, unsigned level, uint64_t ns)
{
    rl_st_run(m, ns);
    uint32_t vector = RL_ST_AUTOVECTOR;
    if (level == 6) {
        vector = rl_mfp_iack(m->mfp, ns);
    } else if (level == 4) {
        m->vbl_pend = false;
    } else if (level == 2) {
        m->hbl_pend = false;
    }
    update_ipl(m, ns);
    return vector;
}

void rl_st_beam(rl_st *m, uint64_t ns, unsigned *line, unsigned *cycle)
{
    rl_st_run(m, ns);
    if (line)
        *line = m->glue.line;
    if (cycle)
        *cycle = (unsigned)(rl_st_cycle(m, ns) - m->glue.line_start);
}

bool rl_st_display_enable(rl_st *m, uint64_t ns)
{
    rl_st_run(m, ns);
    return m->glue.de;
}

uint32_t rl_st_video_counter(rl_st *m, uint64_t ns)
{
    rl_st_run(m, ns);
    return counter_now(m, rl_st_cycle(m, ns), NULL);
}

unsigned rl_st_line_cycles(const rl_st *m)
{
    return m->glue.line_cycles;
}

unsigned rl_st_frame_lines(const rl_st *m)
{
    return m->glue.lines;
}

const uint16_t *rl_st_frame(const rl_st *m, unsigned *width, unsigned *height)
{
    return rl_shifter_frame(&m->shifter, width, height);
}

uint8_t *rl_st_ram_ptr(rl_st *m, uint32_t addr)
{
    uint32_t l0 = m->logical[0], l1 = m->logical[1];
    if (addr >= l0 + l1)
        return NULL;
    if (addr < l0)
        return m->phys[0] ? m->ram + addr % m->phys[0] : NULL;
    return m->phys[1] ? m->ram + m->phys[0] + (addr - l0) % m->phys[1] : NULL;
}

/// coverage: atarist/hardware mmu.memconfig
static void set_memconfig(rl_st *m, uint8_t value)
{
    m->memcfg = value & 0x0Fu;
    m->logical[0] = m->phys[0] ? bank_sizes[(m->memcfg >> 2) & 3u] : 0u;
    m->logical[1] = m->phys[1] ? bank_sizes[m->memcfg & 3u] : 0u;
}

static rl_st_status mem_read8(rl_st *m, uint32_t a, uint8_t *v)
{
    if (a < 8u && m->rom_len) {
        *v = a < m->rom_len ? m->rom[a] : 0xFFu;
        return RL_ST_OK;
    }
    if (a < m->logical[0] + m->logical[1]) {
        const uint8_t *p = rl_st_ram_ptr(m, a);
        *v = p ? *p : 0xFFu;
        return RL_ST_OK;
    }
    if (a < 0xE00000u)
        return RL_ST_BUS_ERROR;
    if (a < 0xF00000u) {
        uint32_t i = a - 0xE00000u;
        *v = m->rom_base == RL_ST_ROM_E00000 && i < m->rom_len ? m->rom[i] : 0xFFu;
        return RL_ST_OK;
    }
    if (a < 0xFA0000u)
        return RL_ST_BUS_ERROR;
    if (a < 0xFC0000u) {
        uint32_t i = a - RL_ST_CART_BASE;
        *v = i < m->cart_len ? m->cart[i] : 0xFFu;
        return RL_ST_OK;
    }
    if (a < 0xFF0000u) {
        uint32_t i = a - RL_ST_ROM_FC0000;
        *v = m->rom_base == RL_ST_ROM_FC0000 && i < m->rom_len ? m->rom[i] : 0xFFu;
        return RL_ST_OK;
    }
    return RL_ST_BUS_ERROR;
}

static rl_st_status mem_write8(rl_st *m, uint32_t a, uint8_t v)
{
    if (a < m->logical[0] + m->logical[1]) {
        uint8_t *p = rl_st_ram_ptr(m, a);
        if (p)
            *p = v;
        return RL_ST_OK;
    }
    return RL_ST_BUS_ERROR;
}

int rl_st_peek(const rl_st *m, uint32_t addr)
{
    uint8_t v;
    uint32_t a = addr & RL_ST_ADDR_MASK;
    if (a >= IO_BASE || mem_read8((rl_st *)m, a, &v) != RL_ST_OK)
        return -1;
    return v;
}

static uint8_t palette_mask_hi(const rl_st *m)
{
    return m->cfg.model == RL_ST_MODEL_STE ? 0x0Fu : 0x07u;
}

static uint16_t palette_mask(const rl_st *m)
{
    return m->cfg.model == RL_ST_MODEL_STE ? 0x0FFFu : 0x0777u;
}

/// coverage: atarist/hardware video.base video.counter video.sync ste.video.baselow
static uint8_t io_video_read(rl_st *m, uint32_t a, uint64_t ns)
{
    bool ste = m->cfg.model == RL_ST_MODEL_STE;
    switch (a) {
    case 0xFF8201:
        return (uint8_t)(m->video_base >> 16);
    case 0xFF8203:
        return (uint8_t)(m->video_base >> 8);
    case 0xFF8205:
        return (uint8_t)(counter_now(m, rl_st_cycle(m, ns), NULL) >> 16);
    case 0xFF8207:
        return (uint8_t)(counter_now(m, rl_st_cycle(m, ns), NULL) >> 8);
    case 0xFF8209:
        return (uint8_t)counter_now(m, rl_st_cycle(m, ns), NULL);
    case 0xFF820A:
        return (uint8_t)(m->sync | 0xFCu);
    case 0xFF820D:
        return ste ? (uint8_t)m->video_base : 0xFFu;
    case 0xFF820F:
        return ste ? m->line_offset : 0xFFu;
    case 0xFF8260:
        return (uint8_t)(m->shift_mode | 0xFCu);
    case 0xFF8264:
    case 0xFF8265:
        return ste ? m->hscroll : 0xFFu;
    default:
        break;
    }
    if (a >= 0xFF8240u && a < 0xFF8260u) {
        unsigned i = (a - 0xFF8240u) >> 1;
        return (a & 1u) ? (uint8_t)m->palette[i] : (uint8_t)(m->palette[i] >> 8);
    }
    return 0xFFu;
}

static void io_video_write(rl_st *m, uint32_t a, uint8_t v, uint64_t ns)
{
    bool ste = m->cfg.model == RL_ST_MODEL_STE;
    switch (a) {
    case 0xFF8201:
        m->video_base = (m->video_base & 0x00FFFFu) | (uint32_t)v << 16;
        return;
    case 0xFF8203:
        m->video_base = (m->video_base & 0xFF00FFu) | (uint32_t)v << 8;
        return;
    case 0xFF820D:
        if (ste)
            m->video_base = (m->video_base & 0xFFFF00u) | (v & 0xFEu);
        return;
    case 0xFF820F:
        if (ste)
            m->line_offset = v;
        return;
    case 0xFF820A:
        m->sync = v & 3u;
        return;
    case 0xFF8260:
        m->shift_mode = v & 3u;
        return;
    case 0xFF8264:
    case 0xFF8265:
        if (ste)
            m->hscroll = v & 0x0Fu;
        return;
    case 0xFF8205:
    case 0xFF8207:
    case 0xFF8209:
        if (ste) {
            uint32_t partial;
            uint32_t cur = counter_now(m, rl_st_cycle(m, ns), &partial);
            unsigned sh = a == 0xFF8205u ? 16u : a == 0xFF8207u ? 8u : 0u;
            uint32_t nv = (cur & ~(0xFFu << sh)) | (uint32_t)v << sh;
            nv &= RL_ST_ADDR_MASK & ~1u;
            m->glue.counter = (nv - partial) & RL_ST_ADDR_MASK;
        }
        return;
    default:
        break;
    }
    if (a >= 0xFF8240u && a < 0xFF8260u) {
        unsigned i = (a - 0xFF8240u) >> 1;
        uint16_t w = m->palette[i];
        w = (a & 1u) ? (uint16_t)((w & 0xFF00u) | v) : (uint16_t)((w & 0x00FFu) | (uint16_t)(v & palette_mask_hi(m)) << 8);
        m->palette[i] = w & palette_mask(m);
        rl_shifter_palette(&m->shifter, rl_st_cycle(m, ns), i, m->palette[i]);
    }
}

/// coverage: atarist/hardware acia.kbd acia.midi hdc.acsi
static rl_st_status io_read8(rl_st *m, uint32_t a, uint64_t ns, uint8_t *v)
{
    *v = 0xFFu;
    if (a >= 0xFFFC00u) {
        if (a >= 0xFFFC08u)
            return RL_ST_BUS_ERROR;
        if (!(a & 1u)) {
            rl_acia *c = (a & 4u) ? m->midi : m->kbd;
            *v = rl_acia_read(c, ns, (a >> 1) & 1u);
        }
        return RL_ST_OK;
    }
    if (a >= 0xFFFA00u && a < 0xFFFB00u) {
        unsigned reg = ((a - 0xFFFA00u) >> 1) & 0x1Fu;
        if ((a & 1u) && reg < RL_MFP_REGS)
            *v = rl_mfp_read(m->mfp, ns, reg);
        return RL_ST_OK;
    }
    if (a >= 0xFF8800u && a < 0xFF8900u) {
        if (!(a & 3u))
            *v = rl_ay_read(&m->ym, ns);
        return RL_ST_OK;
    }
    if (a >= 0xFF8600u && a < 0xFF8610u) {
        if (a < 0xFF8608u) {
            uint16_t w = rl_st_dma_read16(m, ns, a & 2u);
            *v = (a & 1u) ? (uint8_t)w : (uint8_t)(w >> 8);
        } else if (a == 0xFF8609u || a == 0xFF860Bu || a == 0xFF860Du) {
            *v = rl_st_dma_addr_read(m, (a - 0xFF8609u) >> 1);
        }
        return RL_ST_OK;
    }
    if (a >= 0xFF8200u && a < 0xFF8300u) {
        *v = io_video_read(m, a, ns);
        return RL_ST_OK;
    }
    if (a < 0xFF8010u) {
        if (a == 0xFF8001u)
            *v = m->memcfg;
        return RL_ST_OK;
    }
    if (m->cfg.model == RL_ST_MODEL_STE) {
        if (a >= 0xFF8900u && a < 0xFF8940u) {
            *v = m->ste_io[0][a - 0xFF8900u];
            return RL_ST_OK;
        }
        if (a >= 0xFF8A00u && a < 0xFF8A40u) {
            *v = m->ste_io[1][a - 0xFF8A00u];
            return RL_ST_OK;
        }
        if (a >= 0xFF9200u && a < 0xFF9240u) {
            *v = m->ste_io[2][a - 0xFF9200u];
            return RL_ST_OK;
        }
    }
    return RL_ST_BUS_ERROR;
}

/// coverage: atarist/hardware ste.dmasound ste.microwire blitter ste.video.lineoffset ste.video.hscroll
static rl_st_status io_write8(rl_st *m, uint32_t a, uint64_t ns, uint8_t v)
{
    if (a >= 0xFFFC00u) {
        if (a >= 0xFFFC08u)
            return RL_ST_BUS_ERROR;
        if (!(a & 1u)) {
            rl_acia *c = (a & 4u) ? m->midi : m->kbd;
            rl_acia_write(c, ns, (a >> 1) & 1u, v);
        }
        return RL_ST_OK;
    }
    if (a >= 0xFFFA00u && a < 0xFFFB00u) {
        unsigned reg = ((a - 0xFFFA00u) >> 1) & 0x1Fu;
        if ((a & 1u) && reg < RL_MFP_REGS)
            rl_mfp_write(m->mfp, ns, reg, v);
        return RL_ST_OK;
    }
    if (a >= 0xFF8800u && a < 0xFF8900u) {
        if (!(a & 1u)) {
            if (a & 2u)
                rl_ay_write(&m->ym, ns, v);
            else
                rl_ay_select(&m->ym, ns, v);
        }
        return RL_ST_OK;
    }
    if (a >= 0xFF8600u && a < 0xFF8610u) {
        if (a < 0xFF8608u) {
            uint16_t w = (a & 1u) ? v : (uint16_t)(v << 8);
            rl_st_dma_write16(m, ns, a & 2u, w);
        } else if (a == 0xFF8609u || a == 0xFF860Bu || a == 0xFF860Du) {
            rl_st_dma_addr_write(m, (a - 0xFF8609u) >> 1, v);
        }
        return RL_ST_OK;
    }
    if (a >= 0xFF8200u && a < 0xFF8300u) {
        io_video_write(m, a, v, ns);
        return RL_ST_OK;
    }
    if (a < 0xFF8010u) {
        if (a == 0xFF8001u)
            set_memconfig(m, v);
        return RL_ST_OK;
    }
    if (m->cfg.model == RL_ST_MODEL_STE) {
        if (a >= 0xFF8900u && a < 0xFF8940u) {
            m->ste_io[0][a - 0xFF8900u] = v;
            return RL_ST_OK;
        }
        if (a >= 0xFF8A00u && a < 0xFF8A40u) {
            m->ste_io[1][a - 0xFF8A00u] = v;
            return RL_ST_OK;
        }
        if (a >= 0xFF9200u && a < 0xFF9240u) {
            m->ste_io[2][a - 0xFF9200u] = v;
            return RL_ST_OK;
        }
    }
    return RL_ST_BUS_ERROR;
}

static bool dma_word_reg(uint32_t a)
{
    return a >= 0xFF8604u && a < 0xFF8608u;
}

/// coverage: atarist/hardware bus.supervisor bus.error bus.address
static rl_st_status read_unit(rl_st *m, uint32_t a, unsigned n, bool super, uint64_t ns, uint32_t *v)
{
    if (!super && (a < 0x800u || a >= IO_BASE))
        return RL_ST_BUS_ERROR;
    *v = 0;
    if (a >= IO_BASE) {
        rl_st_run(m, ns);
        if (n == 2 && dma_word_reg(a)) {
            *v = rl_st_dma_read16(m, ns, a & 2u);
            return RL_ST_OK;
        }
        for (unsigned i = 0; i < n; i++) {
            uint8_t b;
            rl_st_status s = io_read8(m, a + i, ns, &b);
            if (s != RL_ST_OK)
                return s;
            *v = *v << 8 | b;
        }
        return RL_ST_OK;
    }
    run_events(m, ns);
    for (unsigned i = 0; i < n; i++) {
        uint8_t b;
        rl_st_status s = mem_read8(m, a + i, &b);
        if (s != RL_ST_OK)
            return s;
        *v = *v << 8 | b;
    }
    return RL_ST_OK;
}

static rl_st_status write_unit(rl_st *m, uint32_t a, unsigned n, bool super, uint64_t ns, uint32_t v)
{
    if (!super && (a < 0x800u || a >= IO_BASE))
        return RL_ST_BUS_ERROR;
    if (a >= IO_BASE) {
        rl_st_run(m, ns);
        if (n == 2 && dma_word_reg(a)) {
            rl_st_dma_write16(m, ns, a & 2u, (uint16_t)v);
            return RL_ST_OK;
        }
        for (unsigned i = 0; i < n; i++) {
            rl_st_status s = io_write8(m, a + i, ns, (uint8_t)(v >> (8u * (n - 1u - i))));
            if (s != RL_ST_OK)
                return s;
        }
        return RL_ST_OK;
    }
    run_events(m, ns);
    for (unsigned i = 0; i < n; i++) {
        rl_st_status s = mem_write8(m, a + i, (uint8_t)(v >> (8u * (n - 1u - i))));
        if (s != RL_ST_OK)
            return s;
    }
    return RL_ST_OK;
}

rl_st_status rl_st_read(rl_st *m, uint32_t addr, unsigned size, bool supervisor, uint64_t ns, uint32_t *value)
{
    uint32_t a = addr & RL_ST_ADDR_MASK;
    if (size != 1 && size != 2 && size != 4)
        return RL_ST_BUS_ERROR;
    if (size > 1 && (a & 1u))
        return RL_ST_ADDRESS_ERROR;
    if (size < 4)
        return read_unit(m, a, size, supervisor, ns, value);
    uint32_t hi, lo;
    rl_st_status s = read_unit(m, a, 2, supervisor, ns, &hi);
    if (s != RL_ST_OK)
        return s;
    s = read_unit(m, (a + 2u) & RL_ST_ADDR_MASK, 2, supervisor, rl_st_ns(m, rl_st_cycle(m, ns) + 4u), &lo);
    if (s != RL_ST_OK)
        return s;
    *value = hi << 16 | lo;
    return RL_ST_OK;
}

rl_st_status rl_st_write(rl_st *m, uint32_t addr, unsigned size, bool supervisor, uint64_t ns, uint32_t value)
{
    uint32_t a = addr & RL_ST_ADDR_MASK;
    if (size != 1 && size != 2 && size != 4)
        return RL_ST_BUS_ERROR;
    if (size > 1 && (a & 1u))
        return RL_ST_ADDRESS_ERROR;
    if (size < 4)
        return write_unit(m, a, size, supervisor, ns, value);
    rl_st_status s = write_unit(m, a, 2, supervisor, ns, value >> 16);
    if (s != RL_ST_OK)
        return s;
    return write_unit(m, (a + 2u) & RL_ST_ADDR_MASK, 2, supervisor, rl_st_ns(m, rl_st_cycle(m, ns) + 4u),
                      value & 0xFFFFu);
}

/// coverage: atarist/hardware mmu.ram
static bool phys_banks(unsigned kib, uint32_t out[2])
{
    static const struct {
        unsigned kib;
        uint32_t b0, b1;
    } table[] = {
        {256, 0x20000u, 0x20000u},   {512, 0x80000u, 0},         {640, 0x80000u, 0x20000u},
        {1024, 0x80000u, 0x80000u},  {2048, 0x200000u, 0},       {2176, 0x200000u, 0x20000u},
        {2560, 0x200000u, 0x80000u}, {4096, 0x200000u, 0x200000u},
    };
    for (unsigned i = 0; i < sizeof table / sizeof table[0]; i++) {
        if (table[i].kib == kib) {
            out[0] = table[i].b0;
            out[1] = table[i].b1;
            return true;
        }
    }
    return false;
}

static uint8_t bank_code(uint32_t size)
{
    return size == 0x80000u ? 1u : size == 0x200000u ? 2u : 0u;
}

/// coverage: atarist/hardware mfp.wiring
static void apply_gpip(rl_st *m, uint64_t ns)
{
    for (unsigned p = 0; p < 8; p++)
        rl_mfp_gpio_w(m->mfp, ns, p, (m->gpip_pins >> p) & 1u);
}

/// coverage: atarist/hardware mfp.clock
bool rl_st_init(rl_st *m, const rl_st_config *cfg)
{
    memset(m, 0, sizeof *m);
    m->cfg = *cfg;
    if (!phys_banks(cfg->ram_kib, m->phys))
        return false;
    m->cpu_hz = cfg->ntsc ? RL_ST_CPU_HZ_NTSC : RL_ST_CPU_HZ_PAL;
    m->ram_size = m->phys[0] + m->phys[1];
    m->ram = calloc(m->ram_size, 1);
    m->mfp = rl_mfp_new(RL_ST_MFP_HZ);
    m->kbd = rl_acia_new(RL_ST_ACIA_HZ);
    m->midi = rl_acia_new(RL_ST_ACIA_HZ);
    m->wd = rl_wd_new(RL_WD_WD1772, RL_ST_FDC_HZ, 0x57A7u);
    rl_ay_config yc = {.variant = RL_AY_YM2149, .ports = 2, .clock_num = RL_ST_YM_HZ, .clock_den = 1};
    if (!m->ram || !m->mfp || !m->kbd || !m->midi || !m->wd || !rl_ay_init(&m->ym, &yc, NULL, on_ym_port, m) ||
        !rl_shifter_init(&m->shifter, cfg->mono, cfg->model == RL_ST_MODEL_STE)) {
        rl_st_free(m);
        return false;
    }
    set_memconfig(m, (uint8_t)(bank_code(m->phys[0]) << 2 | bank_code(m->phys[1])));

    rl_mfp_hooks mh = {.user = m, .irq = on_mfp_irq};
    rl_mfp_set_hooks(m->mfp, &mh);
    rl_mfp_set_tdo_usart_clock(m->mfp, true);
    rl_acia_hooks kh = {.user = m, .irq = on_kbd_irq, .tx_byte = on_kbd_tx};
    rl_acia_set_hooks(m->kbd, &kh);
    rl_acia_hooks dh = {.user = m, .irq = on_midi_irq, .tx_byte = on_midi_tx};
    rl_acia_set_hooks(m->midi, &dh);
    rl_wd_callbacks(m->wd, on_drq, on_intrq, m);
    for (unsigned i = 0; i < RL_ST_DRIVES; i++)
        rl_floppy_drive_init(&m->drives[i], &rl_floppy_35_dd, 0x5700u + i);
    m->drive_sel = -1;
    rl_wd_set_drive(m->wd, 0, NULL);
    m->gpip_pins = (uint8_t)(cfg->mono ? 0x7Fu : 0xFFu);
    rl_st_reset(m, 0);
    return true;
}

void rl_st_free(rl_st *m)
{
    if (m->wd) {
        rl_wd_free(m->wd);
        for (unsigned i = 0; i < RL_ST_DRIVES; i++)
            rl_floppy_drive_free(&m->drives[i]);
    }
    if (m->mfp)
        rl_mfp_free(m->mfp);
    if (m->kbd)
        rl_acia_free(m->kbd);
    if (m->midi)
        rl_acia_free(m->midi);
    rl_shifter_free(&m->shifter);
    free(m->ram);
    free(m->rom);
    free(m->cart);
    memset(m, 0, sizeof *m);
}

void rl_st_set_hooks(rl_st *m, const rl_st_hooks *hooks)
{
    m->hooks = *hooks;
}

void rl_st_reset(rl_st *m, uint64_t ns)
{
    m->hbl_pend = m->vbl_pend = m->mfp_irq = m->kbd_irq = m->midi_irq = m->fdc_intrq = false;
    m->pin_n = 0;
    m->dma.drq = false;
    m->gpip_pins = (uint8_t)((m->cfg.mono ? 0x7Fu : 0xFFu));
    m->video_base = 0;
    m->line_offset = 0;
    m->hscroll = 0;
    m->sync = 0;
    m->glue.counter = 0;
    m->shift_mode = m->cfg.mono ? 2u : 0u;
    memset(m->palette, 0, sizeof m->palette);
    rl_shifter_reset(&m->shifter);
    memset(m->ste_io, 0, sizeof m->ste_io);
    rl_mfp_reset(m->mfp, ns);
    rl_acia_reset(m->kbd, ns);
    rl_acia_reset(m->midi, ns);
    rl_wd_reset(m->wd, ns);
    rl_ikbd_reset(&m->ikbd, ns);
    rl_ay_reset(&m->ym);
    m->ym_pins[0] = m->ym_pins[1] = 0xFFu;
    rl_st_dma_reset(m);
    rl_st_floppy_select(m, ns, 0xFFu);
    apply_gpip(m, ns);
    m->glue.frames = 0;
    line_begin(m, rl_st_cycle(m, ns), 0);
    m->now = ns;
    update_ipl(m, ns);
}

/// coverage: atarist/hardware rom.tos
bool rl_st_load_rom(rl_st *m, const uint8_t *data, uint32_t len, uint32_t base)
{
    if (len == 0 || !data) {
        free(m->rom);
        m->rom = NULL;
        m->rom_len = 0;
        return true;
    }
    uint32_t max = base == RL_ST_ROM_E00000 ? RL_ST_ROM_MAX : base == RL_ST_ROM_FC0000 ? 0x30000u : 0;
    if (len > max)
        return false;
    uint8_t *p = malloc(len);
    if (!p)
        return false;
    memcpy(p, data, len);
    free(m->rom);
    m->rom = p;
    m->rom_len = len;
    m->rom_base = base;
    return true;
}

/// coverage: atarist/hardware rom.cart
bool rl_st_load_cart(rl_st *m, const uint8_t *data, uint32_t len)
{
    if (len == 0 || !data) {
        free(m->cart);
        m->cart = NULL;
        m->cart_len = 0;
        return true;
    }
    if (len > RL_ST_CART_MAX)
        return false;
    uint8_t *p = malloc(len);
    if (!p)
        return false;
    memcpy(p, data, len);
    free(m->cart);
    m->cart = p;
    m->cart_len = len;
    return true;
}

void rl_st_insert_disk(rl_st *m, unsigned unit, rl_floppy_image *img, uint64_t ns)
{
    if (unit >= RL_ST_DRIVES)
        return;
    rl_st_run(m, ns);
    if (img)
        rl_floppy_drive_insert(&m->drives[unit], ns, img);
    else
        rl_floppy_drive_eject(&m->drives[unit], ns);
    m->disks[unit] = img;
}

void rl_st_gpip_input(rl_st *m, uint64_t ns, unsigned pin, bool level)
{
    if (pin > 3 && pin != 6)
        return;
    rl_st_run(m, ns);
    rl_st_pin_event(m, ns, PIN_GPIP, pin, level);
    pins_flush(m);
}

void rl_st_key(rl_st *m, uint64_t ns, uint8_t scancode, bool down)
{
    rl_st_run(m, ns);
    rl_ikbd_key(&m->ikbd, ns, scancode, down);
    rl_ikbd_run(&m->ikbd, ns, m->kbd);
}

void rl_st_mouse_move(rl_st *m, uint64_t ns, int dx, int dy)
{
    rl_st_run(m, ns);
    rl_ikbd_mouse_move(&m->ikbd, ns, dx, dy);
    rl_ikbd_run(&m->ikbd, ns, m->kbd);
}

void rl_st_mouse_buttons(rl_st *m, uint64_t ns, uint8_t buttons)
{
    rl_st_run(m, ns);
    rl_ikbd_mouse_buttons(&m->ikbd, ns, buttons);
    rl_ikbd_run(&m->ikbd, ns, m->kbd);
}

void rl_st_joystick(rl_st *m, uint64_t ns, unsigned port, uint8_t bits)
{
    rl_st_run(m, ns);
    rl_ikbd_joystick(&m->ikbd, ns, port, bits);
    rl_ikbd_run(&m->ikbd, ns, m->kbd);
}

void rl_st_midi_in(rl_st *m, uint64_t ns, uint8_t byte)
{
    rl_st_run(m, ns);
    rl_acia_rx_byte(m->midi, byte);
}

size_t rl_st_audio_drain(rl_st *m, rl_ay_sample *out, size_t max)
{
    return rl_ay_drain(&m->ym, out, max);
}

static uint8_t *reserve(rl_stw *w, size_t n)
{
    uint8_t *p = NULL;
    if (w->p) {
        if (w->n + n <= w->cap)
            p = w->p + w->n;
        else
            w->bad = true;
    }
    w->n += n;
    return p;
}

/// coverage: atarist/hardware ym.regs
static void ym_save(const rl_ay *y, rl_stw *w)
{
    rl_ay_state s;
    rl_ay_save(y, &s);
    const PSG *p = &s.psg;
    stw_bytes(w, p->reg, sizeof p->reg);
    stw_u32(w, (uint32_t)p->out);
    stw_u32(w, p->clk);
    stw_u32(w, p->rate);
    stw_u32(w, p->base_incr);
    stw_u8(w, p->quality);
    stw_u8(w, p->clk_div);
    for (unsigned i = 0; i < 3; i++) {
        stw_u16(w, p->count[i]);
        stw_u8(w, p->volume[i]);
        stw_u16(w, p->freq[i]);
        stw_u8(w, p->edge[i]);
        stw_u8(w, p->tmask[i]);
        stw_u8(w, p->nmask[i]);
        stw_u16(w, (uint16_t)p->ch_out[i]);
    }
    stw_u32(w, p->mask);
    stw_u32(w, p->base_count);
    stw_u8(w, p->env_ptr);
    stw_u8(w, p->env_face);
    stw_u8(w, p->env_continue);
    stw_u8(w, p->env_attack);
    stw_u8(w, p->env_alternate);
    stw_u8(w, p->env_hold);
    stw_u8(w, p->env_pause);
    stw_u16(w, p->env_freq);
    stw_u32(w, p->env_count);
    stw_u32(w, p->noise_seed);
    stw_u8(w, p->noise_scaler);
    stw_u8(w, p->noise_count);
    stw_u8(w, p->noise_freq);
    stw_u32(w, p->realstep);
    stw_u32(w, p->psgtime);
    stw_u32(w, p->psgstep);
    stw_u32(w, p->freq_limit);
    stw_u8(w, p->adr);
    stw_bytes(w, s.regs, sizeof s.regs);
    stw_u8(w, s.reg);
    stw_u8(w, s.pins[0]);
    stw_u8(w, s.pins[1]);
    stw_u8(w, s.divided);
    stw_u64(w, s.samples);
    stw_u64(w, s.next_ns);
    stw_u64(w, s.frac);
}

static bool ym_load(rl_st *m, rl_str *r)
{
    rl_ay_state s;
    rl_ay_save(&m->ym, &s);
    PSG *p = &s.psg;
    str_bytes(r, p->reg, sizeof p->reg);
    p->out = (int32_t)str_u32(r);
    p->clk = str_u32(r);
    p->rate = str_u32(r);
    p->base_incr = str_u32(r);
    p->quality = str_u8(r);
    p->clk_div = str_u8(r);
    for (unsigned i = 0; i < 3; i++) {
        p->count[i] = str_u16(r);
        p->volume[i] = str_u8(r);
        p->freq[i] = str_u16(r);
        p->edge[i] = str_u8(r);
        p->tmask[i] = str_u8(r);
        p->nmask[i] = str_u8(r);
        p->ch_out[i] = (int16_t)str_u16(r);
    }
    p->mask = str_u32(r);
    p->base_count = str_u32(r);
    p->env_ptr = str_u8(r);
    p->env_face = str_u8(r);
    p->env_continue = str_u8(r);
    p->env_attack = str_u8(r);
    p->env_alternate = str_u8(r);
    p->env_hold = str_u8(r);
    p->env_pause = str_u8(r);
    p->env_freq = str_u16(r);
    p->env_count = str_u32(r);
    p->noise_seed = str_u32(r);
    p->noise_scaler = str_u8(r);
    p->noise_count = str_u8(r);
    p->noise_freq = str_u8(r);
    p->realstep = str_u32(r);
    p->psgtime = str_u32(r);
    p->psgstep = str_u32(r);
    p->freq_limit = str_u32(r);
    p->adr = str_u8(r);
    str_bytes(r, s.regs, sizeof s.regs);
    s.reg = str_u8(r) & 15u;
    s.pins[0] = str_u8(r);
    s.pins[1] = str_u8(r);
    s.divided = str_u8(r) != 0;
    s.samples = str_u64(r);
    s.next_ns = str_u64(r);
    s.frac = str_u64(r);
    if (r->bad || s.frac >= s.cfg.clock_num)
        return false;
    rl_ay_restore(&m->ym, &s);
    m->ym_pins[0] = s.pins[0];
    m->ym_pins[1] = s.pins[1];
    return true;
}

static void save_all(const rl_st *m, rl_stw *w)
{
    stw_u32(w, STATE_MAGIC);
    stw_u32(w, STATE_VERSION);
    stw_u8(w, (uint8_t)m->cfg.model);
    stw_u8(w, m->cfg.ntsc);
    stw_u8(w, m->cfg.mono);
    stw_u32(w, m->cfg.ram_kib);
    stw_u8(w, m->memcfg);
    stw_u32(w, m->logical[0]);
    stw_u32(w, m->logical[1]);
    stw_u64(w, m->now);
    stw_u32(w, m->video_base);
    stw_u8(w, m->line_offset);
    stw_u8(w, m->hscroll);
    stw_u8(w, m->sync);
    stw_u8(w, m->shift_mode);
    for (unsigned i = 0; i < 16; i++)
        stw_u16(w, m->palette[i]);
    stw_bytes(w, m->ste_io, sizeof m->ste_io);
    const rl_st_glue *g = &m->glue;
    stw_u64(w, g->line_start);
    stw_u32(w, g->line);
    stw_u8(w, g->stage);
    stw_u16(w, g->line_cycles);
    stw_u16(w, g->de_start);
    stw_u16(w, g->de_end);
    stw_u16(w, g->tb_at);
    stw_u16(w, g->reload_line);
    stw_u16(w, g->lines);
    stw_u16(w, g->de_first);
    stw_u16(w, g->de_lines);
    stw_u8(w, g->de);
    stw_u32(w, g->counter);
    stw_u64(w, g->frames);
    stw_u8(w, m->hbl_pend);
    stw_u8(w, m->vbl_pend);
    stw_u8(w, m->mfp_irq);
    stw_u8(w, m->kbd_irq);
    stw_u8(w, m->midi_irq);
    stw_u8(w, m->fdc_intrq);
    stw_u8(w, m->ipl);
    stw_u8(w, m->gpip_pins);
    stw_u8(w, (uint8_t)(m->drive_sel + 1));
    stw_u8(w, (uint8_t)m->side);
    const rl_st_dma *d = &m->dma;
    stw_u32(w, d->addr);
    stw_u16(w, d->count);
    stw_u16(w, d->mode);
    stw_u8(w, d->error);
    stw_bytes(w, d->fifo, sizeof d->fifo);
    stw_u8(w, d->fifo_n);
    stw_u8(w, d->fifo_pos);
    stw_u16(w, d->sector_bytes);
    stw_u8(w, d->drq);
    stw_u8(w, (uint8_t)m->pin_n);
    for (unsigned i = 0; i < m->pin_n; i++) {
        stw_u64(w, m->pins[i].ns);
        stw_u8(w, m->pins[i].kind);
        stw_u8(w, m->pins[i].pin);
        stw_u8(w, m->pins[i].level);
    }
    ym_save(&m->ym, w);
    rl_ikbd_save(&m->ikbd, w);
    size_t n = rl_mfp_state_size();
    stw_u32(w, (uint32_t)n);
    uint8_t *p = reserve(w, n);
    if (p)
        rl_mfp_save(m->mfp, p);
    n = rl_acia_state_size();
    stw_u32(w, (uint32_t)n);
    p = reserve(w, n);
    if (p)
        rl_acia_save(m->kbd, p);
    p = reserve(w, n);
    if (p)
        rl_acia_save(m->midi, p);
    n = rl_wd_state_size();
    stw_u32(w, (uint32_t)n);
    p = reserve(w, n);
    if (p)
        rl_wd_save(m->wd, p);
    for (unsigned i = 0; i < RL_ST_DRIVES; i++) {
        stw_u8(w, m->disks[i] != NULL);
        n = rl_floppy_drive_state_size();
        stw_u32(w, (uint32_t)n);
        p = reserve(w, n);
        if (p)
            rl_floppy_drive_state_save(&m->drives[i], p);
        if (m->disks[i]) {
            n = rl_floppy_image_dirty_size(m->disks[i]);
            stw_u32(w, (uint32_t)n);
            p = reserve(w, n);
            if (p)
                rl_floppy_image_dirty_save(m->disks[i], p, n);
        }
    }
    n = rl_shifter_state_size(&m->shifter);
    stw_u32(w, (uint32_t)n);
    p = reserve(w, n);
    if (p)
        rl_shifter_save(&m->shifter, p, n);
    stw_u32(w, m->ram_size);
    stw_bytes(w, m->ram, m->ram_size);
}

size_t rl_st_state_size(const rl_st *m)
{
    rl_stw w = {0};
    save_all(m, &w);
    return w.n;
}

size_t rl_st_save(const rl_st *m, uint8_t *out, size_t len)
{
    rl_stw w = {.p = out, .cap = len};
    save_all(m, &w);
    return w.bad ? 0 : w.n;
}

static const uint8_t *take(rl_str *r, size_t n)
{
    if (r->bad || r->pos + n > r->n) {
        r->bad = true;
        return NULL;
    }
    const uint8_t *p = r->p + r->pos;
    r->pos += n;
    return p;
}

bool rl_st_load(rl_st *m, const uint8_t *in, size_t len)
{
    rl_str r = {.p = in, .n = len};
    if (str_u32(&r) != STATE_MAGIC || str_u32(&r) != STATE_VERSION)
        return false;
    rl_st_model model = (rl_st_model)str_u8(&r);
    bool ntsc = str_u8(&r) != 0;
    bool mono = str_u8(&r) != 0;
    unsigned kib = str_u32(&r);
    if (r.bad || model != m->cfg.model || ntsc != m->cfg.ntsc || mono != m->cfg.mono || kib != m->cfg.ram_kib)
        return false;
    m->memcfg = str_u8(&r);
    m->logical[0] = str_u32(&r);
    m->logical[1] = str_u32(&r);
    m->now = str_u64(&r);
    m->video_base = str_u32(&r);
    m->line_offset = str_u8(&r);
    m->hscroll = str_u8(&r);
    m->sync = str_u8(&r);
    m->shift_mode = str_u8(&r);
    for (unsigned i = 0; i < 16; i++)
        m->palette[i] = str_u16(&r);
    str_bytes(&r, m->ste_io, sizeof m->ste_io);
    rl_st_glue *g = &m->glue;
    g->line_start = str_u64(&r);
    g->line = str_u32(&r);
    g->stage = str_u8(&r);
    g->line_cycles = str_u16(&r);
    g->de_start = str_u16(&r);
    g->de_end = str_u16(&r);
    g->tb_at = str_u16(&r);
    g->reload_line = str_u16(&r);
    g->lines = str_u16(&r);
    g->de_first = str_u16(&r);
    g->de_lines = str_u16(&r);
    g->de = str_u8(&r) != 0;
    g->counter = str_u32(&r);
    g->frames = str_u64(&r);
    m->hbl_pend = str_u8(&r) != 0;
    m->vbl_pend = str_u8(&r) != 0;
    m->mfp_irq = str_u8(&r) != 0;
    m->kbd_irq = str_u8(&r) != 0;
    m->midi_irq = str_u8(&r) != 0;
    m->fdc_intrq = str_u8(&r) != 0;
    m->ipl = str_u8(&r);
    m->gpip_pins = str_u8(&r);
    int sel = (int)str_u8(&r) - 1;
    m->side = str_u8(&r) & 1u;
    rl_st_dma *d = &m->dma;
    d->addr = str_u32(&r);
    d->count = str_u16(&r);
    d->mode = str_u16(&r);
    d->error = str_u8(&r) != 0;
    str_bytes(&r, d->fifo, sizeof d->fifo);
    d->fifo_n = str_u8(&r);
    d->fifo_pos = str_u8(&r);
    d->sector_bytes = str_u16(&r);
    d->drq = str_u8(&r) != 0;
    m->pin_n = str_u8(&r);
    if (r.bad || m->pin_n > sizeof m->pins / sizeof m->pins[0] || sel < -1 || sel >= RL_ST_DRIVES || g->stage > 5 ||
        d->fifo_n > 16 || d->fifo_pos > 16)
        return false;
    for (unsigned i = 0; i < m->pin_n; i++) {
        m->pins[i].ns = str_u64(&r);
        m->pins[i].kind = str_u8(&r);
        m->pins[i].pin = str_u8(&r) & 7u;
        m->pins[i].level = str_u8(&r) != 0;
    }
    if (!ym_load(m, &r) || !rl_ikbd_load(&m->ikbd, &r))
        return false;
    const uint8_t *p;
    size_t n = str_u32(&r);
    if (n != rl_mfp_state_size() || !(p = take(&r, n)) || !rl_mfp_load(m->mfp, p, n))
        return false;
    n = str_u32(&r);
    if (n != rl_acia_state_size() || !(p = take(&r, n)) || !rl_acia_load(m->kbd, p, n) || !(p = take(&r, n)) ||
        !rl_acia_load(m->midi, p, n))
        return false;
    n = str_u32(&r);
    if (n != rl_wd_state_size() || !(p = take(&r, n)) || !rl_wd_load(m->wd, p, n))
        return false;
    for (unsigned i = 0; i < RL_ST_DRIVES; i++) {
        bool present = str_u8(&r) != 0;
        if (present != (m->disks[i] != NULL))
            return false;
        n = str_u32(&r);
        if (n != rl_floppy_drive_state_size() || !(p = take(&r, n)) || !rl_floppy_drive_state_load(&m->drives[i], p, n))
            return false;
        if (present) {
            n = str_u32(&r);
            if (!(p = take(&r, n)) || !rl_floppy_image_dirty_load(m->disks[i], p, n))
                return false;
        }
    }
    n = str_u32(&r);
    if (!(p = take(&r, n)) || rl_shifter_load(&m->shifter, p, n) != n)
        return false;
    if (str_u32(&r) != m->ram_size || !(p = take(&r, m->ram_size)))
        return false;
    memcpy(m->ram, p, m->ram_size);
    m->drive_sel = sel;
    rl_wd_set_drive(m->wd, m->now, sel < 0 ? NULL : &m->drives[sel]);
    if (m->hooks.irq)
        m->hooks.irq(m->hooks.user, m->ipl, m->now);
    return true;
}

#include "machine.h"

#include <stdio.h>
#include <string.h>

enum {
    CLOCK_PAL = 985248,
    CLOCK_NTSC = 1022727,
    DEFAULT_SID_RATE = 44100
};

uint8_t rl_c64_pla(uint16_t in)
{
    bool cas = (in & RL_C64_PLA_CAS) != 0;
    bool loram = (in & RL_C64_PLA_LORAM) != 0;
    bool hiram = (in & RL_C64_PLA_HIRAM) != 0;
    bool charen = (in & RL_C64_PLA_CHAREN) != 0;
    bool va14 = (in & RL_C64_PLA_VA14) != 0;
    bool a15 = (in & RL_C64_PLA_A15) != 0;
    bool a14 = (in & RL_C64_PLA_A14) != 0;
    bool a13 = (in & RL_C64_PLA_A13) != 0;
    bool a12 = (in & RL_C64_PLA_A12) != 0;
    bool ba = (in & RL_C64_PLA_BA) != 0;
    bool aec = (in & RL_C64_PLA_AEC) != 0;
    bool rd = (in & RL_C64_PLA_RW) != 0;
    bool exrom = (in & RL_C64_PLA_EXROM) != 0;
    bool game = (in & RL_C64_PLA_GAME) != 0;
    bool va13 = (in & RL_C64_PLA_VA13) != 0;
    bool va12 = (in & RL_C64_PLA_VA12) != 0;

    bool cpu = !aec;
    bool d000 = a15 && a14 && !a13 && a12 && cpu;
    bool cart16 = !exrom && !game;
    bool ultimax = exrom && !game;

    bool p0 = loram && hiram && a15 && !a14 && a13 && cpu && rd && game;
    bool p1 = hiram && a15 && a14 && a13 && cpu && rd && game;
    bool p2 = hiram && a15 && a14 && a13 && cpu && rd && cart16;
    bool p3 = hiram && !charen && d000 && rd && game;
    bool p4 = loram && !charen && d000 && rd && game;
    bool p5 = hiram && !charen && d000 && rd && cart16;
    bool p6 = va14 && !va13 && va12 && aec && game;
    bool p7 = va14 && !va13 && va12 && aec && cart16;
    bool p9 = hiram && charen && d000 && ba && rd && game;
    bool p10 = hiram && charen && d000 && !rd && game;
    bool p11 = loram && charen && d000 && ba && rd && game;
    bool p12 = loram && charen && d000 && !rd && game;
    bool p13 = hiram && charen && d000 && ba && rd && cart16;
    bool p14 = hiram && charen && d000 && !rd && cart16;
    bool p15 = loram && charen && d000 && ba && rd && cart16;
    bool p16 = loram && charen && d000 && !rd && cart16;
    bool p17 = d000 && ba && rd && ultimax;
    bool p18 = d000 && !rd && ultimax;
    bool p19 = loram && hiram && a15 && !a14 && !a13 && cpu && rd && !exrom;
    bool p20 = a15 && !a14 && !a13 && cpu && ultimax;
    bool p21 = hiram && a15 && !a14 && a13 && cpu && rd && cart16;
    bool p22 = a15 && a14 && a13 && cpu && ultimax;
    bool p23 = va13 && va12 && aec && ultimax;
    bool p24 = !a15 && !a14 && a12 && ultimax;
    bool p25 = !a15 && !a14 && a13 && ultimax;
    bool p26 = !a15 && a14 && ultimax;
    bool p27 = a15 && !a14 && a13 && ultimax;
    bool p28 = a15 && a14 && !a13 && !a12 && ultimax;
    bool p30 = cas;
    bool p31 = !cas && d000 && !rd;

    bool casram = p0 || p1 || p2 || p3 || p4 || p5 || p6 || p7 || p9 || p10 || p11 || p12 || p13 || p14 || p15 || p16 || p17 || p18 || p19 ||
                  p20 || p21 || p22 || p23 || p24 || p25 || p26 || p27 || p28 || p30;
    bool basic = !p0;
    bool kernal = !(p1 || p2);
    bool charom = !(p3 || p4 || p5 || p6 || p7);
    bool grw = !p31;
    bool io = !(p9 || p10 || p11 || p12 || p13 || p14 || p15 || p16 || p17 || p18);
    bool roml = !(p19 || p20);
    bool romh = !(p21 || p22 || p23);

    return (uint8_t)((casram ? RL_C64_PLA_CASRAM : 0u) | (basic ? RL_C64_PLA_BASIC : 0u) | (kernal ? RL_C64_PLA_KERNAL : 0u) |
                     (charom ? RL_C64_PLA_CHAROM : 0u) | (grw ? RL_C64_PLA_GRW : 0u) | (io ? RL_C64_PLA_IO : 0u) |
                     (roml ? RL_C64_PLA_ROML : 0u) | (romh ? RL_C64_PLA_ROMH : 0u));
}

static uint8_t port_lines(const rl_c64_machine *m) { return (uint8_t)((m->port & m->ddr) | (~m->ddr & m->port_ext)); }

static uint8_t port_value(const rl_c64_machine *m, uint64_t cycle)
{
    uint8_t v = port_lines(m) & 0x3Fu;
    for (unsigned i = 0; i < 2; i++) {
        uint8_t bit = (uint8_t)(0x40u << i);
        bool high;
        if (m->ddr & bit)
            high = (m->port & bit) != 0;
        else
            high = (m->fade_val & bit) && cycle >= m->fade_start[i] && cycle - m->fade_start[i] < m->fade_cycles;
        if (high)
            v |= bit;
    }
    return v;
}

static uint16_t pla_base(const rl_c64_machine *m)
{
    uint8_t lines = port_lines(m);
    uint16_t in = 0;
    if (lines & 0x01u)
        in |= RL_C64_PLA_LORAM;
    if (lines & 0x02u)
        in |= RL_C64_PLA_HIRAM;
    if (lines & 0x04u)
        in |= RL_C64_PLA_CHAREN;
    if (m->exrom)
        in |= RL_C64_PLA_EXROM;
    if (m->game)
        in |= RL_C64_PLA_GAME;
    return in;
}

static void remap(rl_c64_machine *m)
{
    uint16_t base = pla_base(m);
    for (unsigned rw = 0; rw < 2; rw++) {
        for (unsigned nib = 0; nib < 16; nib++) {
            uint16_t in = base | RL_C64_PLA_VA14 | RL_C64_PLA_BA;
            if (!rw)
                in |= RL_C64_PLA_RW;
            if (nib & 8u)
                in |= RL_C64_PLA_A15;
            if (nib & 4u)
                in |= RL_C64_PLA_A14;
            if (nib & 2u)
                in |= RL_C64_PLA_A13;
            if (nib & 1u)
                in |= RL_C64_PLA_A12;
            m->cpu_pla[rw][nib] = rl_c64_pla(in);
        }
    }
    for (unsigned idx = 0; idx < 4; idx++) {
        uint16_t in = base | RL_C64_PLA_BA | RL_C64_PLA_AEC | RL_C64_PLA_RW | RL_C64_PLA_A15 | RL_C64_PLA_A14 | RL_C64_PLA_A13 | RL_C64_PLA_A12;
        if (m->vic_n_va14)
            in |= RL_C64_PLA_VA14;
        if (idx & 2u)
            in |= RL_C64_PLA_VA13;
        if (idx & 1u)
            in |= RL_C64_PLA_VA12;
        m->vic_pla[idx] = rl_c64_pla(in);
    }
}

static rl_c64_source decode(const rl_c64_machine *m, uint16_t addr, bool write)
{
    uint8_t out = m->cpu_pla[write ? 1 : 0][addr >> 12];
    if (!(out & RL_C64_PLA_IO))
        return RL_C64_SRC_IO;
    if (!(out & RL_C64_PLA_ROML))
        return RL_C64_SRC_ROML;
    if (!(out & RL_C64_PLA_ROMH))
        return RL_C64_SRC_ROMH;
    if (!(out & RL_C64_PLA_BASIC))
        return RL_C64_SRC_BASIC;
    if (!(out & RL_C64_PLA_KERNAL))
        return RL_C64_SRC_KERNAL;
    if (!(out & RL_C64_PLA_CHAROM))
        return RL_C64_SRC_CHAR;
    if (!(out & RL_C64_PLA_CASRAM))
        return RL_C64_SRC_RAM;
    return RL_C64_SRC_OPEN;
}

rl_c64_source rl_c64_source_of(const rl_c64_machine *m, uint16_t addr, bool write) { return decode(m, addr, write); }

uint8_t rl_c64_vic_read(const rl_c64_machine *m, uint16_t addr)
{
    addr &= 0x3FFFu;
    uint8_t sel = m->vic_pla[(addr >> 12) & 3u];
    if (!(sel & RL_C64_PLA_CHAROM))
        return m->cfg.chargen ? m->cfg.chargen[addr & 0xFFFu] : 0xFFu;
    if (!(sel & RL_C64_PLA_ROMH))
        return m->romh[0x1000u | (addr & 0xFFFu)];
    if (!(sel & RL_C64_PLA_CASRAM))
        return m->ram[((uint32_t)m->vic_bank << 14) | addr];
    return 0xFFu;
}

bool rl_c64_vic_is_charrom(const rl_c64_machine *m, uint16_t addr)
{
    return !(m->vic_pla[((addr & 0x3FFFu) >> 12) & 3u] & RL_C64_PLA_CHAROM);
}

static void irq_update(rl_c64_machine *m, uint64_t cycle)
{
    bool cur = m->vic_irq || m->cia1_irq || m->exp_irq;
    if (cur && !m->irq_prev)
        m->irq_cycle = cycle;
    m->irq_prev = cur;
}

static void nmi_update(rl_c64_machine *m, uint64_t cycle)
{
    bool cur = m->cia2_irq || m->exp_nmi || m->restore;
    if (cur && !m->nmi_line) {
        m->nmi = true;
        m->nmi_cycle = cycle;
    }
    m->nmi_line = cur;
}

static void pot_update(rl_c64_machine *m)
{
    uint8_t x = 0xFFu;
    uint8_t y = 0xFFu;
    unsigned sel = m->pot_sel & 3u;
    if (sel == 1u) {
        x = m->paddle[0];
        y = m->paddle[1];
    } else if (sel == 2u) {
        x = m->paddle[2];
        y = m->paddle[3];
    } else if (sel == 3u) {
        x = m->paddle[0] < m->paddle[2] ? m->paddle[0] : m->paddle[2];
        y = m->paddle[1] < m->paddle[3] ? m->paddle[1] : m->paddle[3];
    }
    rl_sid_set_pot(&m->sid, x, y);
}

static bool iec_atn(const rl_c64_machine *m) { return !(rl_cia_pa_r(&m->cia2) & 0x08u) && m->dev_atn; }

void rl_c64_iec_lines(const rl_c64_machine *m, bool *atn, bool *clk, bool *data)
{
    uint8_t pa = rl_cia_pa_r(&m->cia2);
    if (atn)
        *atn = !(pa & 0x08u) && m->dev_atn;
    if (clk)
        *clk = !(pa & 0x10u) && m->dev_clk;
    if (data)
        *data = !(pa & 0x20u) && m->dev_data;
}

static void iec_sync(rl_c64_machine *m)
{
    bool level = iec_atn(m);
    if (level != m->atn_seen) {
        m->atn_seen = level;
        rl_cia_flag_w(&m->cia2, level ? 1 : 0);
    }
}

static void cia_irq(void *user, uint64_t cycle, bool asserted)
{
    rl_c64_tag *t = user;
    if (t->which == 1u) {
        t->m->cia1_irq = asserted;
        irq_update(t->m, cycle);
    } else {
        t->m->cia2_irq = asserted;
        nmi_update(t->m, cycle);
    }
}

static void cia1_pa_write(void *user, uint64_t cycle, uint8_t value)
{
    (void)cycle;
    rl_c64_tag *t = user;
    t->m->pot_sel = (uint8_t)(value >> 6);
    pot_update(t->m);
}

static void cia2_pa_write(void *user, uint64_t cycle, uint8_t value)
{
    (void)cycle;
    rl_c64_tag *t = user;
    t->m->vic_n_va14 = (uint8_t)(value & 1u);
    t->m->vic_bank = (uint8_t)(~value & 3u);
    remap(t->m);
}

static uint8_t joy_pull(const rl_c64_machine *m, unsigned port, unsigned paddle_x_bit)
{
    uint8_t pull = (uint8_t)(m->joy[port] & 0x1Fu);
    if (m->paddle_buttons & (1u << paddle_x_bit))
        pull |= 0x04u;
    if (m->paddle_buttons & (2u << paddle_x_bit))
        pull |= 0x08u;
    return pull;
}

static uint8_t cia1_pa_read(void *user)
{
    const rl_c64_machine *m = ((rl_c64_tag *)user)->m;
    uint8_t rows = rl_cia_pb_r(&m->cia1);
    uint8_t pa = (uint8_t)~joy_pull(m, 1, 2);
    for (unsigned c = 0; c < 8; c++)
        if (m->key_col[c] & (uint8_t)~rows)
            pa &= (uint8_t)~(1u << c);
    return pa;
}

static uint8_t cia1_pb_read(void *user)
{
    const rl_c64_machine *m = ((rl_c64_tag *)user)->m;
    uint8_t cols = rl_cia_pa_r(&m->cia1);
    uint8_t pb = (uint8_t)~joy_pull(m, 0, 0);
    for (unsigned c = 0; c < 8; c++)
        if (!(cols & (1u << c)))
            pb &= (uint8_t)~m->key_col[c];
    return pb;
}

static uint8_t cia2_pa_read(void *user)
{
    const rl_c64_machine *m = ((rl_c64_tag *)user)->m;
    bool clk, data;
    rl_c64_iec_lines(m, NULL, &clk, &data);
    return (uint8_t)(0x3Fu | (clk ? 0x40u : 0u) | (data ? 0x80u : 0u));
}

static uint8_t vic_read_cb(void *user, uint16_t addr) { return rl_c64_vic_read(user, addr); }

static bool vic_charrom_cb(void *user, uint16_t addr) { return rl_c64_vic_is_charrom(user, addr); }

static uint8_t vic_color_cb(void *user, uint16_t offset) { return ((rl_c64_machine *)user)->color[offset & 0x3FFu]; }

static void vic_irq_cb(void *user, uint64_t cycle, bool asserted)
{
    rl_c64_machine *m = user;
    m->vic_irq = asserted;
    irq_update(m, cycle);
}

static void vic_frame_cb(void *user, uint64_t cycle)
{
    (void)cycle;
    ((rl_c64_machine *)user)->frames++;
}

bool rl_c64_power_on(rl_c64_machine *m, const rl_c64_config *cfg)
{
    if (cfg->model != RL_C64_PAL && cfg->model != RL_C64_NTSC && cfg->model != RL_C64_NTSC_OLD)
        return false;
    memset(m, 0, sizeof *m);
    m->cfg = *cfg;
    bool pal = cfg->model == RL_C64_PAL;
    m->clock_hz = pal ? CLOCK_PAL : CLOCK_NTSC;
    m->tod_period = m->clock_hz / (pal ? 50u : 60u);
    m->tod_next = m->tod_period;
    m->port_ext = 0x3Fu;
    m->fade_cycles = cfg->cpu == RL_C64_CPU_8500 ? RL_C64_PORT_FADE_8500 : RL_C64_PORT_FADE_6510;
    m->bus = 0xFFu;
    m->exrom = m->game = true;
    memset(m->roml, 0xFF, sizeof m->roml);
    memset(m->romh, 0xFF, sizeof m->romh);
    for (unsigned i = 0; i < 4; i++)
        m->paddle[i] = 0xFFu;
    m->pot_sel = 0;
    m->cass_read = m->srq_dev = m->flag1_level = true;
    m->dev_atn = m->dev_clk = m->dev_data = true;
    m->lp_level = true;
    m->tag1 = (rl_c64_tag){ m, 1u };
    m->tag2 = (rl_c64_tag){ m, 2u };
    m->vic_n_va14 = 1u;
    remap(m);

    rl_vic2_model vm = pal ? RL_VIC2_6569 : (cfg->model == RL_C64_NTSC ? RL_VIC2_6567 : RL_VIC2_6567R56A);
    rl_vic2_pins vp = { m, vic_read_cb, vic_charrom_cb, vic_color_cb, vic_irq_cb, NULL, NULL, vic_frame_cb };
    rl_vic2_init(&m->vic, vm, &vp, m->fb, 0);
    rl_sid_init(&m->sid, (int)m->clock_hz, cfg->sid_rate ? cfg->sid_rate : DEFAULT_SID_RATE, 1.0f);
    rl_cia_pins p1 = { .user = &m->tag1, .irq = cia_irq, .pa_write = cia1_pa_write, .pa_read = cia1_pa_read, .pb_read = cia1_pb_read };
    rl_cia_pins p2 = { .user = &m->tag2, .irq = cia_irq, .pa_write = cia2_pa_write, .pa_read = cia2_pa_read };
    rl_cia_init(&m->cia1, cfg->cia, &p1, 0);
    rl_cia_init(&m->cia2, cfg->cia, &p2, 0);
    m->atn_seen = iec_atn(m);
    m->irq_prev = m->vic_irq || m->cia1_irq;
    pot_update(m);
    return true;
}

static void tod_to(rl_c64_machine *m, uint64_t cycle)
{
    while (m->tod_next <= cycle) {
        uint64_t t = m->tod_next;
        rl_cia_run(&m->cia1, t);
        rl_cia_run(&m->cia2, t);
        rl_cia_tod_pulse(&m->cia1);
        rl_cia_tod_pulse(&m->cia2);
        m->tod_next += m->tod_period;
    }
}

static void run_cia(rl_c64_machine *m, rl_cia *cia, uint64_t cycle)
{
    tod_to(m, cycle);
    rl_cia_run(cia, cycle);
}

void rl_c64_run_to(rl_c64_machine *m, uint64_t cycle)
{
    rl_vic2_run(&m->vic, cycle);
    run_cia(m, &m->cia1, cycle);
    run_cia(m, &m->cia2, cycle);
    rl_sid_run(&m->sid, cycle);
    iec_sync(m);
}

static uint8_t color_read(const rl_c64_machine *m, uint16_t addr) { return (uint8_t)((rl_vic2_bus(&m->vic) & 0xF0u) | (m->color[addr & 0x3FFu] & 0x0Fu)); }

static uint8_t io_read(rl_c64_machine *m, uint16_t addr, uint64_t cycle)
{
    switch ((addr >> 8) & 0xFu) {
    case 0x0:
    case 0x1:
    case 0x2:
    case 0x3: {
        unsigned reg = addr & 0x3Fu;
        rl_vic2_run(&m->vic, cycle);
        return reg < RL_VIC2_REGS ? rl_vic2_read(&m->vic, reg) : 0xFFu;
    }
    case 0x4:
    case 0x5:
    case 0x6:
    case 0x7:
        rl_sid_run(&m->sid, cycle);
        return rl_sid_read(&m->sid, addr & 0x1Fu);
    case 0x8:
    case 0x9:
    case 0xA:
    case 0xB:
        rl_vic2_run(&m->vic, cycle);
        return color_read(m, addr);
    case 0xC:
        run_cia(m, &m->cia1, cycle);
        return rl_cia_read(&m->cia1, addr & 0xFu);
    case 0xD:
        run_cia(m, &m->cia2, cycle);
        return rl_cia_read(&m->cia2, addr & 0xFu);
    default:
        return m->bus;
    }
}

static void io_write(rl_c64_machine *m, uint16_t addr, uint8_t v, uint64_t cycle)
{
    switch ((addr >> 8) & 0xFu) {
    case 0x0:
    case 0x1:
    case 0x2:
    case 0x3: {
        unsigned reg = addr & 0x3Fu;
        rl_vic2_run(&m->vic, cycle);
        if (reg < RL_VIC2_REGS)
            rl_vic2_write(&m->vic, reg, v);
        break;
    }
    case 0x4:
    case 0x5:
    case 0x6:
    case 0x7:
        rl_sid_run(&m->sid, cycle);
        rl_sid_write(&m->sid, addr & 0x1Fu, v);
        break;
    case 0x8:
    case 0x9:
    case 0xA:
    case 0xB:
        if (m->cpu_pla[1][addr >> 12] & RL_C64_PLA_GRW)
            break;
        m->color[addr & 0x3FFu] = (uint8_t)(v & 0x0Fu);
        break;
    case 0xC:
        run_cia(m, &m->cia1, cycle);
        rl_cia_write(&m->cia1, addr & 0xFu, v);
        break;
    case 0xD:
        run_cia(m, &m->cia2, cycle);
        rl_cia_write(&m->cia2, addr & 0xFu, v);
        iec_sync(m);
        break;
    default:
        break;
    }
}

static uint8_t rom_byte(const rl_c64_machine *m, rl_c64_source src, uint16_t addr)
{
    switch (src) {
    case RL_C64_SRC_BASIC:
        return m->cfg.basic ? m->cfg.basic[addr - 0xA000u] : 0xFFu;
    case RL_C64_SRC_KERNAL:
        return m->cfg.kernal ? m->cfg.kernal[addr - 0xE000u] : m->bus;
    case RL_C64_SRC_CHAR:
        return m->cfg.chargen ? m->cfg.chargen[addr & 0xFFFu] : 0xFFu;
    case RL_C64_SRC_ROML:
        return m->roml[addr & 0x1FFFu];
    case RL_C64_SRC_ROMH:
        return m->romh[addr & 0x1FFFu];
    default:
        return 0xFFu;
    }
}

uint8_t rl_c64_read(rl_c64_machine *m, uint16_t addr, uint64_t cycle)
{
    uint8_t v;
    if (addr < 2u) {
        v = addr ? port_value(m, cycle) : m->ddr;
    } else {
        rl_c64_source src = decode(m, addr, false);
        if (src == RL_C64_SRC_RAM)
            v = m->ram[addr];
        else if (src == RL_C64_SRC_IO)
            v = io_read(m, addr, cycle);
        else if (src == RL_C64_SRC_OPEN)
            v = m->bus;
        else
            v = rom_byte(m, src, addr);
    }
    m->bus = v;
    return v;
}

void rl_c64_write(rl_c64_machine *m, uint16_t addr, uint8_t v, uint64_t cycle)
{
    m->bus = v;
    if (addr < 2u) {
        if (addr == 0u) {
            for (unsigned i = 0; i < 2; i++) {
                uint8_t bit = (uint8_t)(0x40u << i);
                if ((m->ddr & bit) && !(v & bit)) {
                    m->fade_val = (uint8_t)((m->fade_val & ~bit) | (m->port & bit));
                    m->fade_start[i] = cycle;
                }
            }
            m->ddr = v;
        } else {
            m->port = v;
        }
        m->ram[addr] = v;
        remap(m);
        return;
    }
    rl_c64_source src = decode(m, addr, true);
    if (src == RL_C64_SRC_RAM)
        m->ram[addr] = v;
    else if (src == RL_C64_SRC_IO)
        io_write(m, addr, v, cycle);
}

uint8_t rl_c64_peek(const rl_c64_machine *m, uint16_t addr)
{
    if (addr < 2u)
        return addr ? port_value(m, rl_vic2_cycle(&m->vic)) : m->ddr;
    rl_c64_source src = decode(m, addr, false);
    if (src == RL_C64_SRC_RAM)
        return m->ram[addr];
    if (src == RL_C64_SRC_OPEN)
        return m->bus;
    if (src != RL_C64_SRC_IO)
        return rom_byte(m, src, addr);
    switch ((addr >> 8) & 0xFu) {
    case 0x0:
    case 0x1:
    case 0x2:
    case 0x3:
        return (addr & 0x3Fu) < RL_VIC2_REGS ? rl_vic2_peek(&m->vic, addr & 0x3Fu) : 0xFFu;
    case 0x4:
    case 0x5:
    case 0x6:
    case 0x7:
        return rl_sid_peek(&m->sid, addr & 0x1Fu);
    case 0x8:
    case 0x9:
    case 0xA:
    case 0xB:
        return color_read(m, addr);
    case 0xC:
        return rl_cia_peek(&m->cia1, addr & 0xFu);
    case 0xD:
        return rl_cia_peek(&m->cia2, addr & 0xFu);
    default:
        return m->bus;
    }
}

uint64_t rl_c64_cpu_after(rl_c64_machine *m, uint64_t cycle, uint32_t n) { return rl_vic2_cpu_after(&m->vic, cycle, n); }

bool rl_c64_irq(rl_c64_machine *m, uint64_t cycle)
{
    rl_vic2_run(&m->vic, cycle);
    run_cia(m, &m->cia1, cycle);
    return m->vic_irq || m->cia1_irq || m->exp_irq;
}

bool rl_c64_take_nmi(rl_c64_machine *m, uint64_t cycle)
{
    run_cia(m, &m->cia2, cycle);
    if (!m->nmi || m->nmi_cycle > cycle)
        return false;
    m->nmi = false;
    return true;
}

uint64_t rl_c64_next_event(rl_c64_machine *m, uint64_t cycle)
{
    rl_c64_run_to(m, cycle);
    uint64_t next = rl_vic2_next_event(&m->vic);
    uint64_t c1 = rl_cia_next_event(&m->cia1);
    uint64_t c2 = rl_cia_next_event(&m->cia2);
    if (c1 < next)
        next = c1;
    if (c2 < next)
        next = c2;
    if (m->tod_next < next)
        next = m->tod_next;
    return next;
}

void rl_c64_update_inputs(rl_c64_machine *m, uint64_t cycle)
{
    rl_c64_run_to(m, cycle);
    bool lp = !(m->joy[0] & 0x10u);
    if (lp != m->lp_level) {
        m->lp_level = lp;
        rl_vic2_lp_w(&m->vic, lp);
    }
    bool flag = m->cass_read && m->srq_dev;
    if (flag != m->flag1_level) {
        m->flag1_level = flag;
        rl_cia_flag_w(&m->cia1, flag ? 1 : 0);
    }
    pot_update(m);
    nmi_update(m, cycle);
    irq_update(m, cycle);
}

void rl_c64_key(rl_c64_machine *m, unsigned col, unsigned row, bool pressed)
{
    if (col > 7u || row > 7u)
        return;
    if (pressed)
        m->key_col[col] |= (uint8_t)(1u << row);
    else
        m->key_col[col] &= (uint8_t)~(1u << row);
}

void rl_c64_iec_set_device(rl_c64_machine *m, bool atn, bool clk, bool data, uint64_t cycle)
{
    rl_c64_run_to(m, cycle);
    m->dev_atn = atn;
    m->dev_clk = clk;
    m->dev_data = data;
    iec_sync(m);
}

void rl_c64_eject_cart(rl_c64_machine *m)
{
    m->exrom = m->game = true;
    m->cart_present = false;
    m->cart_type = 0;
    m->cart_error[0] = '\0';
    memset(m->roml, 0xFF, sizeof m->roml);
    memset(m->romh, 0xFF, sizeof m->romh);
    remap(m);
}

rl_c64_cart_result rl_c64_insert_cart(rl_c64_machine *m, uint16_t type, bool exrom, bool game, const rl_c64_crt_chip *chips, size_t count)
{
    rl_c64_eject_cart(m);
    if (type != 0u) {
        snprintf(m->cart_error, sizeof m->cart_error, "unsupported cartridge type %u", (unsigned)type);
        return RL_C64_CART_UNSUPPORTED;
    }
    for (size_t i = 0; i < count; i++) {
        const rl_c64_crt_chip *c = &chips[i];
        bool ok = c->bank == 0u && c->data && c->size > 0u;
        if (ok && c->load == 0x8000u && c->size <= 0x4000u) {
            uint32_t low = c->size < 0x2000u ? c->size : 0x2000u;
            memcpy(m->roml, c->data, low);
            if (c->size > low)
                memcpy(m->romh, c->data + low, c->size - low);
        } else if (ok && (c->load == 0xA000u || c->load == 0xE000u) && c->size <= 0x2000u) {
            memcpy(m->romh, c->data, c->size);
        } else {
            rl_c64_eject_cart(m);
            snprintf(m->cart_error, sizeof m->cart_error, "bad cartridge chip %zu", i);
            return RL_C64_CART_BAD;
        }
    }
    m->exrom = exrom;
    m->game = game;
    m->cart_type = type;
    m->cart_present = true;
    remap(m);
    return RL_C64_CART_OK;
}

void rl_c64_cart_irq_w(rl_c64_machine *m, bool asserted, uint64_t cycle)
{
    rl_c64_run_to(m, cycle);
    m->exp_irq = asserted;
    irq_update(m, cycle);
}

void rl_c64_cart_nmi_w(rl_c64_machine *m, bool asserted, uint64_t cycle)
{
    rl_c64_run_to(m, cycle);
    m->exp_nmi = asserted;
    nmi_update(m, cycle);
}

void rl_c64_port_reset(rl_c64_machine *m)
{
    m->ddr = 0;
    m->port = 0;
    m->fade_val = 0;
    m->fade_start[0] = m->fade_start[1] = 0;
    remap(m);
}

const uint8_t *rl_c64_framebuffer(const rl_c64_machine *m, unsigned *width, unsigned *height)
{
    if (width)
        *width = RL_VIC2_FB_WIDTH;
    if (height)
        *height = rl_vic2_fb_height(m->vic.model);
    return m->fb;
}

const uint32_t *rl_c64_palette(const rl_c64_machine *m) { return rl_vic2_palette(m->vic.model); }

size_t rl_c64_audio(rl_c64_machine *m, uint64_t cycle, float *out, size_t max)
{
    rl_sid_run(&m->sid, cycle);
    return rl_sid_samples(&m->sid, out, max);
}

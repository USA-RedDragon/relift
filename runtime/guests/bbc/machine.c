/**
 * @file machine.c
 * @brief The BBC Micro machine layer: memory map, paging, SHEILA, the 1 MHz
 * stretch and the interrupt wiring (machine.h).
 */
#include "machine.h"

#include <relift/mos6502/abi.h>

#include <string.h>

#define NS_PER_CYCLE 500u
#define FDC_HZ 8000000u
#define ANDY_END 0x9000u
#define BPLUS_PAGED_END 0xB000u
#define SHADOW_BASE 0xB000u
#define HAZEL_BASE 0x9000u

bool rl_bbc_model_has_1770(rl_bbc_model model) { return model != RL_BBC_B; }

static bool is_master(const rl_bbc_machine *m) { return m->cfg.model == RL_BBC_MASTER; }

static uint64_t ns_of(uint64_t cycle) { return cycle * NS_PER_CYCLE; }

static void update_irq(rl_bbc_machine *m)
{
    bool level = m->sys_irq || m->user_irq || m->acia_irq || (is_master(m) && (m->acccon & RL_BBC_ACC_IRR));
    if (level == m->irq)
        return;
    m->irq = level;
    if (m->cfg.sched) {
        if (level)
            rl_sched_raise(m->cfg.sched, RL_MOS6502_LINE_IRQ);
        else
            rl_sched_lower(m->cfg.sched, RL_MOS6502_LINE_IRQ);
    }
}

static void update_nmi(rl_bbc_machine *m)
{
    bool level = m->fdc_irq || m->fdc_drq || (m->adlc_ie && m->adlc_irq) || m->bus_nmi;
    bool rose = level && !m->nmi_level;
    m->nmi_level = level;
    if (rose) {
        m->nmi_pending = true;
        if (m->cfg.sched)
            rl_sched_raise(m->cfg.sched, RL_MOS6502_LINE_NMI);
    }
}

static void sys_out_irq(void *ctx, uint64_t t, bool level)
{
    rl_bbc_machine *m = ctx;
    (void)t;
    m->sys_irq = level;
    update_irq(m);
}

static void user_out_irq(void *ctx, uint64_t t, bool level)
{
    rl_bbc_machine *m = ctx;
    (void)t;
    m->user_irq = level;
    update_irq(m);
}

static void sys_out_a(void *ctx, uint64_t t, uint8_t value, rl_via6522_cause cause)
{
    rl_bbc_machine *m = ctx;
    (void)cause;
    bbc_slowbus_write_pa(&m->bus, t * 2, value);
}

static void sys_out_b(void *ctx, uint64_t t, uint8_t value, rl_via6522_cause cause)
{
    rl_bbc_machine *m = ctx;
    (void)cause;
    bbc_slowbus_write_pb(&m->bus, t * 2, value);
}

static uint8_t sys_read_a(void *ctx, uint64_t t)
{
    rl_bbc_machine *m = ctx;
    (void)t;
    uint8_t pa = (uint8_t)((m->sys.s.out_a & m->sys.s.ddr_a) | (uint8_t)~m->sys.s.ddr_a);
    if (m->bus.latch & 8u)
        return pa;
    return (uint8_t)((pa & 0x7fu) | (bbc_slowbus_read_pa(&m->bus, pa) & 0x80u));
}

static uint8_t sys_read_b(void *ctx, uint64_t t)
{
    rl_bbc_machine *m = ctx;
    (void)t;
    return (uint8_t)(0xFFu & ~(uint8_t)((m->fire & 3u) << 4));
}

static uint8_t user_read_a(void *ctx, uint64_t t)
{
    (void)t;
    return ((rl_bbc_machine *)ctx)->user_pa_in;
}

static uint8_t user_read_b(void *ctx, uint64_t t)
{
    (void)t;
    return ((rl_bbc_machine *)ctx)->user_pb_in;
}

static void on_ca2(void *ctx, uint64_t time, bool level)
{
    rl_bbc_machine *m = ctx;
    rl_via6522_set_ca2(&m->sys, time / 2, level);
}

static void on_latch(void *ctx, uint64_t time, uint8_t latch)
{
    rl_bbc_machine *m = ctx;
    (void)time;
    m->latch = latch;
}

static void on_line(void *ctx, const rl_mc6845_line *line)
{
    rl_bbc_machine *m = ctx;
    bool shadow = m->cfg.model == RL_BBC_BPLUS ? m->vdusel : (m->cfg.model == RL_BBC_MASTER && (m->acccon & RL_BBC_ACC_D));
    const uint8_t *ram = shadow ? m->ram + SHADOW_BASE - 0x3000u : m->ram;
    bbc_display_line(&m->disp, &m->ula, ram, line, m->crtc.s.mode, m->crtc.s.field, (m->latch & 0x10u) != 0,
                     (m->latch & 0x20u) != 0, false);
}

static void on_vsync(void *ctx, uint64_t time, bool level)
{
    rl_bbc_machine *m = ctx;
    if (level) {
        vidula_vsync(&m->ula);
        bbc_display_vsync(&m->disp);
    }
    rl_via6522_set_ca1(&m->sys, time / 2, level);
}

static void on_drq(void *ctx, uint64_t ns, bool level)
{
    rl_bbc_machine *m = ctx;
    (void)ns;
    m->fdc_drq = level;
    update_nmi(m);
}

static void on_intrq(void *ctx, uint64_t ns, bool level)
{
    rl_bbc_machine *m = ctx;
    (void)ns;
    m->fdc_irq = level;
    update_nmi(m);
}

static void bind(rl_bbc_machine *m)
{
    m->sys.ctx = m;
    m->sys.out_a = sys_out_a;
    m->sys.out_b = sys_out_b;
    m->sys.out_irq = sys_out_irq;
    m->sys.read_a = sys_read_a;
    m->sys.read_b = sys_read_b;
    m->user.ctx = m;
    m->user.out_irq = user_out_irq;
    m->user.read_a = user_read_a;
    m->user.read_b = user_read_b;
    m->bus.ctx = m;
    m->bus.out_ca2 = on_ca2;
    m->bus.out_latch = on_latch;
    m->crtc.ctx = m;
    m->crtc.out_vsync = on_vsync;
    m->crtc.on_line = on_line;
}

bool rl_bbc_power_on(rl_bbc_machine *m, const rl_bbc_config *cfg)
{
    if (!cfg->os || cfg->os_size != RL_BBC_OS_SIZE || (unsigned)cfg->model > RL_BBC_MASTER)
        return false;
    memset(m, 0, sizeof *m);
    m->cfg = *cfg;
    m->user_pa_in = m->user_pb_in = 0xFFu;
    rl_via6522_reset(&m->sys);
    rl_via6522_reset(&m->user);
    rl_mc6845_reset(&m->crtc);
    rl_mc6845_set_div(&m->crtc, 0, 2);
    vidula_reset(&m->ula);
    bind(m);
    bbc_slowbus_reset(&m->bus);
    if (is_master(m)) {
        for (unsigned i = 4; i < 8; i++)
            m->slot[i].ram = m->swram + (size_t)(i - 4) * RL_BBC_SLOT_SIZE;
    }
    rl_via6522_set_ca1(&m->sys, 0, true);
    rl_via6522_set_cb2(&m->sys, 0, true);
    if (rl_bbc_model_has_1770(cfg->model)) {
        m->wd = rl_wd_new(RL_WD_WD1770, FDC_HZ, 0xBBC0u);
        if (!m->wd)
            return false;
        for (unsigned i = 0; i < 2; i++)
            rl_floppy_drive_init(&m->drive[i], &rl_floppy_525_ds80, 0xBBC1u + i);
        rl_wd_callbacks(m->wd, on_drq, on_intrq, m);
        rl_wd_set_drive(m->wd, 0, NULL);
        rl_wd_reset(m->wd, 0);
    }
    return true;
}

void rl_bbc_power_off(rl_bbc_machine *m)
{
    if (m->wd) {
        rl_wd_free(m->wd);
        for (unsigned i = 0; i < 2; i++)
            rl_floppy_drive_free(&m->drive[i]);
        m->wd = NULL;
    }
}

void rl_bbc_set_rom(rl_bbc_machine *m, unsigned slot, const uint8_t *image)
{
    if (slot < RL_BBC_SLOTS) {
        m->slot[slot].rom = image;
        m->slot[slot].ram = NULL;
    }
}

void rl_bbc_set_ram(rl_bbc_machine *m, unsigned slot, uint8_t *buffer)
{
    if (slot < RL_BBC_SLOTS) {
        m->slot[slot].rom = NULL;
        m->slot[slot].ram = buffer;
    }
}

void rl_bbc_set_pc(rl_bbc_machine *m, uint16_t pc) { m->pc = pc; }

void rl_bbc_break(rl_bbc_machine *m, uint64_t cycle)
{
    rl_bbc_run_to(m, cycle);
    uint64_t t = (cycle + 1) >> 1;
    rl_via6522_catch_up(&m->user, t);
    rl_via6522_reset(&m->user);
    m->user_irq = false;
    m->adlc_ie = false;
    if (m->wd)
        rl_wd_reset(m->wd, ns_of(cycle));
    update_irq(m);
    update_nmi(m);
}

static bool one_mhz(uint16_t addr)
{
    uint16_t page = addr & 0xFF00u;
    if (page == 0xFC00u || page == 0xFD00u)
        return true;
    if (page != 0xFE00u)
        return false;
    switch (addr & 0xE0u) {
    case 0x00u:
    case 0x40u:
    case 0x60u:
    case 0xC0u:
        return true;
    default:
        return false;
    }
}

uint32_t rl_bbc_stretch(const rl_bbc_machine *m, uint16_t addr, uint64_t cycle)
{
    (void)m;
    if (!one_mhz(addr))
        return 0;
    return (cycle & 1u) ? 2u : 1u;
}

static bool shadow_view(const rl_bbc_machine *m)
{
    uint16_t pc = m->pc;
    bool vdu = pc >= 0xC000u && pc < 0xE000u;
    switch (m->cfg.model) {
    case RL_BBC_BPLUS:
        if ((pc & 0xF000u) == 0xA000u)
            return m->vdusel && m->ram_page;
        return m->vdusel && vdu;
    case RL_BBC_MASTER:
        return (m->acccon & RL_BBC_ACC_X) || ((m->acccon & RL_BBC_ACC_E) && vdu);
    default:
        return false;
    }
}

static uint16_t paged_ram_end(const rl_bbc_machine *m)
{
    return is_master(m) ? ANDY_END : BPLUS_PAGED_END;
}

static uint8_t mem_read(const rl_bbc_machine *m, uint16_t addr)
{
    if (addr < 0x8000u) {
        if (addr >= 0x3000u && shadow_view(m))
            return m->ram[SHADOW_BASE + (addr - 0x3000u)];
        return m->ram[addr];
    }
    if (addr < 0xC000u) {
        if (m->cfg.model != RL_BBC_B && m->ram_page && addr < paged_ram_end(m))
            return m->ram[addr];
        const rl_bbc_slot *s = &m->slot[m->romsel];
        if (s->rom)
            return s->rom[addr - 0x8000u];
        if (s->ram)
            return s->ram[addr - 0x8000u];
        return 0xFFu;
    }
    if (is_master(m) && (m->acccon & RL_BBC_ACC_Y) && addr < 0xE000u)
        return m->ram[HAZEL_BASE + (addr - 0xC000u)];
    return m->cfg.os[addr - 0xC000u];
}

static void mem_write(rl_bbc_machine *m, uint16_t addr, uint8_t v)
{
    if (addr < 0x8000u) {
        if (addr >= 0x3000u && shadow_view(m))
            m->ram[SHADOW_BASE + (addr - 0x3000u)] = v;
        else
            m->ram[addr] = v;
        return;
    }
    if (addr < 0xC000u) {
        if (m->cfg.model != RL_BBC_B && m->ram_page && addr < paged_ram_end(m)) {
            m->ram[addr] = v;
            return;
        }
        rl_bbc_slot *s = &m->slot[m->romsel];
        if (!s->rom && s->ram)
            s->ram[addr - 0x8000u] = v;
        return;
    }
    if (is_master(m) && (m->acccon & RL_BBC_ACC_Y) && addr < 0xE000u)
        m->ram[HAZEL_BASE + (addr - 0xC000u)] = v;
}

static void catch_devices(rl_bbc_machine *m, uint64_t at)
{
    rl_mc6845_catch_up(&m->crtc, at);
    if (m->wd)
        rl_wd_run(m->wd, ns_of(at));
}

void rl_bbc_run_to(rl_bbc_machine *m, uint64_t cycle)
{
    catch_devices(m, cycle);
    rl_via6522_catch_up(&m->sys, cycle / 2);
    rl_via6522_catch_up(&m->user, cycle / 2);
}

static void fdc_latch_write(rl_bbc_machine *m, uint8_t v, uint64_t at)
{
    if (!m->wd)
        return;
    bool master = is_master(m);
    int ds = (v & 2u) ? 1 : ((v & 1u) ? 0 : -1);
    unsigned side = (v >> (master ? 4 : 2)) & 1u;
    bool fm = (v >> (master ? 5 : 3)) & 1u;
    bool run = master ? (v & 4u) != 0 : (v & 0x20u) != 0;
    uint64_t ns = ns_of(at);
    m->fdc_latch = v;
    rl_floppy_drive *d = ds >= 0 ? &m->drive[ds] : NULL;
    rl_wd_set_drive(m->wd, ns, d);
    if (d)
        rl_floppy_ss_w(d, ns, side);
    rl_wd_set_side(m->wd, ns, side);
    rl_wd_set_single_density(m->wd, ns, fm);
    if (!run)
        rl_wd_reset(m->wd, ns);
}

static uint8_t adc_read(const rl_bbc_machine *m, unsigned reg)
{
    (void)m;
    switch (reg & 3u) {
    case 0: return 0x40u;
    case 1: return 0x80u;
    default: return 0x00u;
    }
}

static void romsel_write(rl_bbc_machine *m, uint8_t v)
{
    m->romsel = v & 0x0Fu;
    m->ram_page = m->cfg.model != RL_BBC_B && (v & 0x80u);
}

static void acccon_write(rl_bbc_machine *m, uint8_t v)
{
    m->acccon = v;
    update_irq(m);
}

static uint8_t sheila_read(rl_bbc_machine *m, uint16_t addr, uint64_t at)
{
    unsigned off = addr & 0xFFu;
    bool master = is_master(m);
    uint64_t t = at >> 1;
    if (off < 0x08u)
        return (off & 1u) ? rl_mc6845_read_reg(&m->crtc, at) : rl_mc6845_read_status(&m->crtc, at);
    if (off < 0x10u)
        return (off & 1u) ? 0x00u : 0x02u;
    if (off < 0x18u)
        return 0xFEu;
    if (off < 0x20u) {
        if (master)
            return adc_read(m, off);
        m->adlc_ie = false;
        update_nmi(m);
        return 0xFEu;
    }
    if (off < 0x30u) {
        if (!master) {
            m->adlc_ie = true;
            update_nmi(m);
            return 0xFEu;
        }
        if (off >= 0x28u && m->wd)
            return rl_wd_read(m->wd, ns_of(at), off & 3u);
        return 0xFEu;
    }
    if (off < 0x40u) {
        if (!master)
            return 0xFEu;
        switch ((off >> 2) & 3u) {
        case 0: return m->romsel;
        case 1: return m->acccon;
        case 2: m->adlc_ie = false; update_nmi(m); return 0xFEu;
        default: m->adlc_ie = true; update_nmi(m); return 0xFEu;
        }
    }
    if (off < 0x60u)
        return rl_via6522_read(&m->sys, t, off & 15u);
    if (off < 0x80u)
        return rl_via6522_read(&m->user, t, off & 15u);
    if (off < 0xA0u) {
        if (m->cfg.model == RL_BBC_BPLUS && off >= 0x84u && m->wd)
            return rl_wd_read(m->wd, ns_of(at), off & 3u);
        return m->cfg.model == RL_BBC_B ? 0xFFu : 0xFEu;
    }
    if (off >= 0xC0u && off < 0xE0u && !master)
        return adc_read(m, off);
    return 0xFEu;
}

static void sheila_write(rl_bbc_machine *m, uint16_t addr, uint8_t v, uint64_t at)
{
    unsigned off = addr & 0xFFu;
    bool master = is_master(m);
    uint64_t t = at >> 1;
    if (off < 0x08u) {
        if (off & 1u)
            rl_mc6845_write_reg(&m->crtc, at, v);
        else
            rl_mc6845_write_addr(&m->crtc, at, v);
    } else if (off < 0x10u) {
        if (!(off & 1u))
            m->acia_control = v;
    } else if (off < 0x18u) {
        m->serial_ula = v;
    } else if (off < 0x20u) {
        if (!master) {
            m->adlc_ie = false;
            update_nmi(m);
        } else {
            m->adc_control = v;
        }
    } else if (off < 0x30u) {
        if (!master || off < 0x24u) {
            if (off & 1u) {
                vidula_write_palette(&m->ula, v);
            } else {
                vidula_write_control(&m->ula, v);
                rl_mc6845_set_div(&m->crtc, at, (uint8_t)vidula_char_div(&m->ula));
            }
        } else if (off < 0x28u) {
            fdc_latch_write(m, v, at);
        } else if (m->wd) {
            rl_wd_write(m->wd, ns_of(at), off & 3u, v);
        }
    } else if (off < 0x40u) {
        if (!master) {
            if ((off & 7u) == 0)
                romsel_write(m, v);
            else if ((off & 7u) == 4 && m->cfg.model == RL_BBC_BPLUS)
                m->vdusel = (v & 0x80u) != 0;
            return;
        }
        switch ((off >> 2) & 3u) {
        case 0: romsel_write(m, v); break;
        case 1: acccon_write(m, v); break;
        case 2: m->adlc_ie = false; update_nmi(m); break;
        default: m->adlc_ie = true; update_nmi(m); break;
        }
    } else if (off < 0x60u) {
        rl_via6522_write(&m->sys, t, off & 15u, v);
    } else if (off < 0x80u) {
        rl_via6522_write(&m->user, t, off & 15u, v);
    } else if (off < 0xA0u) {
        if (m->cfg.model == RL_BBC_BPLUS && m->wd) {
            if (off < 0x84u)
                fdc_latch_write(m, v, at);
            else
                rl_wd_write(m->wd, ns_of(at), off & 3u, v);
        }
    } else if (off >= 0xC0u && off < 0xE0u && !master) {
        m->adc_control = v;
    }
}

static uint64_t access_time(uint64_t cycle, uint32_t stretch) { return stretch ? ((cycle + 1u) & ~(uint64_t)1u) : cycle; }

uint8_t rl_bbc_read(rl_bbc_machine *m, uint16_t addr, uint64_t cycle)
{
    m->stretch = rl_bbc_stretch(m, addr, cycle);
    if (addr < 0xFC00u || addr > 0xFEFFu)
        return mem_read(m, addr);
    uint64_t at = access_time(cycle, m->stretch);
    catch_devices(m, at);
    if (is_master(m) && (m->acccon & RL_BBC_ACC_TST))
        return m->cfg.os[addr - 0xC000u];
    if (addr < 0xFE00u)
        return 0xFFu;
    return sheila_read(m, addr, at);
}

void rl_bbc_write(rl_bbc_machine *m, uint16_t addr, uint8_t v, uint64_t cycle)
{
    m->stretch = rl_bbc_stretch(m, addr, cycle);
    if (addr < 0xFC00u || addr > 0xFEFFu) {
        mem_write(m, addr, v);
        return;
    }
    uint64_t at = access_time(cycle, m->stretch);
    catch_devices(m, at);
    if (addr >= 0xFE00u)
        sheila_write(m, addr, v, at);
}

uint8_t rl_bbc_peek(const rl_bbc_machine *m, uint16_t addr)
{
    if (addr < 0xFC00u || addr > 0xFEFFu)
        return mem_read(m, addr);
    if (is_master(m) && (m->acccon & RL_BBC_ACC_TST))
        return m->cfg.os[addr - 0xC000u];
    return 0xFFu;
}

bool rl_bbc_irq(rl_bbc_machine *m, uint64_t cycle)
{
    rl_bbc_run_to(m, cycle);
    return m->irq;
}

bool rl_bbc_take_nmi(rl_bbc_machine *m)
{
    if (!m->nmi_pending)
        return false;
    m->nmi_pending = false;
    if (m->cfg.sched)
        rl_sched_lower(m->cfg.sched, RL_MOS6502_LINE_NMI);
    return true;
}

uint64_t rl_bbc_next_event(rl_bbc_machine *m, uint64_t cycle)
{
    uint64_t next = RL_BBC_NEVER;
    uint64_t v = rl_via6522_next_event(&m->sys);
    if (v != RL_VIA6522_NEVER && v * 2 < next)
        next = v * 2;
    v = rl_via6522_next_event(&m->user);
    if (v != RL_VIA6522_NEVER && v * 2 < next)
        next = v * 2;
    v = rl_mc6845_next_event(&m->crtc);
    if (v != RL_MC6845_NEVER && v < next)
        next = v;
    if (m->wd) {
        uint64_t w = rl_wd_next_event(m->wd, ns_of(cycle));
        if (w != UINT64_MAX && (w + NS_PER_CYCLE - 1) / NS_PER_CYCLE < next)
            next = (w + NS_PER_CYCLE - 1) / NS_PER_CYCLE;
    }
    return next;
}

void rl_bbc_set_adlc_irq(rl_bbc_machine *m, bool level)
{
    m->adlc_irq = level;
    update_nmi(m);
}

void rl_bbc_set_bus_nmi(rl_bbc_machine *m, bool level)
{
    m->bus_nmi = level;
    update_nmi(m);
}

void rl_bbc_key(rl_bbc_machine *m, uint64_t cycle, unsigned col, unsigned row, bool down)
{
    rl_bbc_run_to(m, cycle);
    bbc_slowbus_key(&m->bus, cycle, col, row, down);
}

void rl_bbc_set_frame_hook(rl_bbc_machine *m, bbc_display_frame_fn fn, void *ctx)
{
    m->disp.on_frame = fn;
    m->disp.ctx = ctx;
}

void rl_bbc_insert_disc(rl_bbc_machine *m, unsigned unit, rl_floppy_image *image, uint64_t cycle)
{
    if (!m->wd || unit > 1)
        return;
    if (image)
        rl_floppy_drive_insert(&m->drive[unit], ns_of(cycle), image);
    else
        rl_floppy_drive_eject(&m->drive[unit], ns_of(cycle));
}

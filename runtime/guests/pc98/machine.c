#include "machine.h"

#include <string.h>

static const rl_pc98_profile_info profiles[RL_PC98_PROFILES] = {
    { "9801f", 0xFFFFFu, RL_PC98_PIT_HZ_5_10, false, 0x0F, false, false, false, false, false, false, false, 0, 0xE3, false, false },
    { "9801vm", 0xFFFFFu, RL_PC98_PIT_HZ_8, true, 0x0F, false, false, true, false, false, true, false, 0, 0xE3, true, true },
    { "9801vx", 0xFFFFFFu, RL_PC98_PIT_HZ_8, true, 0xFF, false, false, true, true, false, true, true, 0x400000, 0xE3, false, true },
    { "9801ra", 0xFFFFFFFFu, RL_PC98_PIT_HZ_8, true, 0xFF, true, true, true, true, false, true, false, 0xC00000, 0xE3, false, true },
    { "9821ap", 0xFFFFFFFFu, RL_PC98_PIT_HZ_8, true, 0xFF, true, true, true, true, true, true, false, 0xE00000, 0xE3, false, true }
};

const rl_pc98_profile_info *rl_pc98_profile_get(rl_pc98_profile p)
{
    return &profiles[p];
}

static uint8_t dma_mem_read(void *user, uint32_t addr)
{
    return rl_pc98_mem_read(user, addr);
}

static void dma_mem_write(void *user, uint32_t addr, uint8_t v)
{
    rl_pc98_mem_write(user, addr, v);
}

static void pit_out(void *user, unsigned ch, bool level, uint64_t ns)
{
    rl_pc98_machine *m = user;
    if (ch == 0)
        rl_pc98_pic_set_line(&m->pic, 0, level);
    (void)ns;
}

static void kbd_irq(void *user, bool level, uint64_t ns)
{
    rl_pc98_machine *m = user;
    (void)ns;
    rl_pc98_pic_set_line(&m->pic, 1, level);
}

static void beeper_sync(rl_pc98_machine *m, uint64_t ns)
{
    rl_pc98_beeper_update(&m->beeper, &m->pit, rl_pc98_ppi_buzzer_on(&m->ppi), ns);
}

static void ppi_port_c(void *user, uint8_t value, uint8_t old, uint64_t ns)
{
    rl_pc98_machine *m = user;
    if ((value ^ old) & RL_PC98_PPI_C_BUZ_STOP)
        rl_pc98_beeper_update(&m->beeper, &m->pit, !(value & RL_PC98_PPI_C_BUZ_STOP), ns);
}

bool rl_pc98_power_on(rl_pc98_machine *m, rl_pc98_profile profile, uint8_t *ext_ram, size_t ext_size)
{
    const rl_pc98_profile_info *info = &profiles[profile];
    if (ext_size > info->ext_ram_bytes)
        return false;
    memset(m, 0, sizeof *m);
    memset(m->rom, 0xFF, sizeof m->rom);
    m->profile = profile;
    m->info = info;
    m->ext_ram = ext_ram;
    m->ext_size = ext_ram ? ext_size : 0;
    m->a20_on = false;
    m->nmi_enabled = false;
    rl_pc98_pic_reset(&m->pic);
    rl_pc98_pit_bus pb = { m, pit_out };
    rl_pc98_pit_reset(&m->pit, info->pit_hz, &pb);
    rl_pc98_beeper_reset(&m->beeper, info->pit_hz);
    rl_pc98_dma_bus db = { m, dma_mem_read, dma_mem_write };
    rl_pc98_dma_reset(&m->dma, info->dma_page_mask, info->ext_dma_pages, &db);
    rl_pc98_ppi_bus ppb = { m, ppi_port_c };
    rl_pc98_ppi_reset(&m->ppi, info->lineage_8mhz, info->dip2, &ppb);
    rl_pc98_ppi_set_v30(&m->ppi, info->v30);
    rl_pc98_ppi_set_graphics_ext(&m->ppi, info->graphics_ext);
    rl_pc98_kbd_bus kb = { m, kbd_irq };
    rl_pc98_kbd_reset(&m->kbd, &kb);
    rl_pc98_rtc_reset(&m->rtc);
    beeper_sync(m, 0);
    return true;
}

void rl_pc98_set_rom(rl_pc98_machine *m, const uint8_t *rom, size_t size)
{
    if (size > RL_PC98_ROM_SIZE)
        size = RL_PC98_ROM_SIZE;
    memcpy(m->rom + (RL_PC98_ROM_SIZE - size), rom, size);
}

void rl_pc98_run_to(rl_pc98_machine *m, uint64_t ns)
{
    if (ns <= m->now_ns)
        return;
    m->now_ns = ns;
    rl_pc98_pit_run(&m->pit, ns);
    rl_pc98_kbd_run(&m->kbd, ns);
}

static uint32_t decode(const rl_pc98_machine *m, uint32_t addr)
{
    addr &= m->info->address_mask;
    if (!m->a20_on)
        addr &= ~0x100000u;
    return addr;
}

static bool high_rom(const rl_pc98_machine *m, uint32_t a, uint32_t *rom_off)
{
    if (!m->info->high_bios_image)
        return false;
    if (a >= 0xFE8000u && a <= 0xFFFFFFu)
        *rom_off = a - 0xFE8000u;
    else if (a >= 0xEE8000u && a <= 0xEFFFFFu)
        *rom_off = a - 0xEE8000u;
    else
        return false;
    return true;
}

uint8_t rl_pc98_mem_read(const rl_pc98_machine *m, uint32_t addr)
{
    uint32_t a = decode(m, addr);
    if (a >= 0x100000u) {
        uint32_t off = a - 0x100000u;
        uint32_t rom_off;
        if (off < m->ext_size)
            return m->ext_ram[off];
        if (high_rom(m, a, &rom_off))
            return m->rom[rom_off];
        return 0xFF;
    }
    if (a < 0xA0000u)
        return m->ram[a];
    if (a < 0xA4000u)
        return m->text[a - 0xA0000u];
    if (a < 0xA8000u)
        return 0xFF;
    if (a < 0xC0000u)
        return m->gfx[m->gfx_access_page & 1][a - 0xA8000u];
    if (a < 0xE0000u)
        return 0xFF;
    if (a < 0xE8000u)
        return (m->info->eplane && m->eplane_enabled) ? m->eplane[m->gfx_access_page & 1][a - 0xE0000u] : 0xFF;
    return m->rom[a - 0xE8000u];
}

void rl_pc98_mem_write(rl_pc98_machine *m, uint32_t addr, uint8_t v)
{
    uint32_t a = decode(m, addr);
    if (a >= 0x100000u) {
        uint32_t off = a - 0x100000u;
        if (off < m->ext_size)
            m->ext_ram[off] = v;
        return;
    }
    if (a < 0xA0000u)
        m->ram[a] = v;
    else if (a < 0xA4000u)
        m->text[a - 0xA0000u] = v;
    else if (a >= 0xA8000u && a < 0xC0000u)
        m->gfx[m->gfx_access_page & 1][a - 0xA8000u] = v;
    else if (a >= 0xE0000u && a < 0xE8000u && m->info->eplane && m->eplane_enabled)
        m->eplane[m->gfx_access_page & 1][a - 0xE0000u] = v;
}

static void rtc_sync(rl_pc98_machine *m, uint64_t ns)
{
    rl_pc98_run_to(m, ns);
}

static bool is_pit_port(uint16_t port)
{
    return port == 0x71 || port == 0x73 || port == 0x75 || port == 0x77;
}

bool rl_pc98_port_is_core(const rl_pc98_machine *m, uint16_t port)
{
    switch (port) {
    case 0x00: case 0x02: case 0x08: case 0x0A:
    case 0x20: case 0x22:
    case 0x31: case 0x33: case 0x35: case 0x37: case 0x42:
    case 0x41: case 0x43:
    case 0x50: case 0x52:
    case 0xF2:
        return true;
    case 0xF6:
        return m->info->a20_nmi_port;
    default:
        break;
    }
    if (is_pit_port(port))
        return true;
    if (port >= 0x01 && port <= 0x1F && (port & 1) && (port <= 0x0F || port >= 0x11))
        return true;
    if (port == 0x21 || port == 0x23 || port == 0x25 || port == 0x27 || port == 0x29)
        return true;
    return m->info->ext_dma_pages && port >= 0x0E05 && port <= 0x0E0B && (port & 1);
}

uint8_t rl_pc98_io_read(rl_pc98_machine *m, uint16_t port, uint64_t ns)
{
    uint8_t v = 0xFF;
    rtc_sync(m, ns);
    switch (port) {
    case 0x00: case 0x08:
        return rl_pc98_pic_read0(&m->pic, (port >> 3) & 1);
    case 0x02: case 0x0A:
        return rl_pc98_pic_read1(&m->pic, (port >> 3) & 1);
    case 0x22:
        return m->rtc_latch22;
    case 0x31: case 0x33: case 0x35: case 0x37: case 0x42:
        rl_pc98_ppi_read(&m->ppi, port, rl_pc98_rtc_cdat(&m->rtc), &v);
        return v;
    case 0x41: case 0x43:
        rl_pc98_kbd_read(&m->kbd, port, ns, &v);
        return v;
    case 0x71: return rl_pc98_pit_read_data(&m->pit, 0, ns);
    case 0x73: return rl_pc98_pit_read_data(&m->pit, 1, ns);
    case 0x75: return rl_pc98_pit_read_data(&m->pit, 2, ns);
    case 0xF2:
        return m->a20_on ? 0xFE : 0xFF;
    case 0xF6:
        if (m->info->a20_nmi_port)
            return (uint8_t)((m->a20_on ? 0 : 1) | (m->nmi_enabled ? 2 : 0));
        return 0xFF;
    default:
        break;
    }
    if (rl_pc98_dma_read(&m->dma, port, &v))
        return v;
    return 0xFF;
}

void rl_pc98_io_write(rl_pc98_machine *m, uint16_t port, uint8_t v, uint64_t ns)
{
    rtc_sync(m, ns);
    switch (port) {
    case 0x00: case 0x08:
        rl_pc98_pic_write0(&m->pic, (port >> 3) & 1, v);
        return;
    case 0x02: case 0x0A:
        rl_pc98_pic_write1(&m->pic, (port >> 3) & 1, v);
        return;
    case 0x20:
        rl_pc98_rtc_write(&m->rtc, v, m->host_unix);
        return;
    case 0x22:
        m->rtc_latch22 = v;
        return;
    case 0x35: case 0x37:
        rl_pc98_ppi_write(&m->ppi, port, v, ns);
        return;
    case 0x41: case 0x43:
        rl_pc98_kbd_write(&m->kbd, port, v, ns);
        return;
    case 0x50:
        m->nmi_enabled = false;
        return;
    case 0x52:
        m->nmi_enabled = true;
        return;
    case 0x71: rl_pc98_pit_write_data(&m->pit, 0, v, ns); beeper_sync(m, ns); return;
    case 0x73: rl_pc98_pit_write_data(&m->pit, 1, v, ns); beeper_sync(m, ns); return;
    case 0x75: rl_pc98_pit_write_data(&m->pit, 2, v, ns); beeper_sync(m, ns); return;
    case 0x77:
        rl_pc98_pit_write_control(&m->pit, v, ns);
        beeper_sync(m, ns);
        return;
    case 0xF2:
        m->a20_on = true;
        if (m->profile == RL_PC98_9801VM)
            rl_pc98_ppi_set_v30(&m->ppi, true);
        return;
    case 0xF6:
        if (m->info->a20_nmi_port) {
            if (v == 0x02)
                m->a20_on = true;
            else if (v == 0x03)
                m->a20_on = false;
        }
        return;
    default:
        break;
    }
    rl_pc98_dma_write(&m->dma, port, v);
}

bool rl_pc98_irq_pending(rl_pc98_machine *m, uint64_t ns)
{
    rl_pc98_run_to(m, ns);
    return rl_pc98_pic_pending(&m->pic);
}

uint8_t rl_pc98_acknowledge(rl_pc98_machine *m, uint64_t ns)
{
    rl_pc98_run_to(m, ns);
    return rl_pc98_pic_acknowledge(&m->pic).vector;
}

uint64_t rl_pc98_next_event(rl_pc98_machine *m)
{
    uint64_t a = rl_pc98_pit_next_event(&m->pit);
    uint64_t b = rl_pc98_kbd_next_event(&m->kbd);
    return a < b ? a : b;
}

void rl_pc98_beeper_samples(const rl_pc98_machine *m, int16_t *out, size_t n, uint32_t rate, uint64_t start_ns)
{
    rl_pc98_beeper_render(&m->beeper, out, n, rate, start_ns);
}

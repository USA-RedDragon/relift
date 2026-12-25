#include "machine.h"

#include <string.h>

bool rl_a8_model_is_xl(rl_a8_model model) { return model != RL_A8_400 && model != RL_A8_800; }

static bool is_xl(const rl_a8_machine *m) { return rl_a8_model_is_xl(m->cfg.model); }

static uint8_t open_bus(const rl_a8_machine *m) { return is_xl(m) ? 0xFFu : m->bus; }

static uint8_t os_byte(const rl_a8_machine *m, uint16_t addr)
{
    if (!m->cfg.os)
        return 0xFF;
    if (is_xl(m))
        return m->cfg.os[(uint16_t)(addr - 0xC000u)];
    return m->cfg.os[(uint16_t)(addr - 0xD800u)];
}

static bool in_ram(const rl_a8_machine *m, uint16_t addr) { return addr < m->ram_size; }

#define PAGE_SIZE (1u << RL_A8_PAGE_SHIFT)

/** @brief Where the RAM byte whose store is at store (seen at CPU address addr) lives now: the window while its page is shown there. */
static uint8_t *live(rl_a8_machine *m, uint8_t *store, uint16_t addr)
{
    if (m->win) {
        uint8_t *s = m->shown[addr >> RL_A8_PAGE_SHIFT];
        if (s && s + (addr & (PAGE_SIZE - 1u)) == store)
            return &m->win[addr];
    }
    return store;
}

static uint8_t *bank_ptr(rl_a8_machine *m, uint16_t addr, int bank)
{
    if (bank >= 0 && addr >= 0x4000u && addr < 0x8000u)
        return live(m, &m->xram[(uint32_t)bank * 0x4000u + (addr - 0x4000u)], addr);
    return in_ram(m, addr) ? live(m, &m->ram[addr], addr) : NULL;
}

static uint8_t ram_byte(const rl_a8_machine *m, uint16_t addr) { return *live((rl_a8_machine *)m, (uint8_t *)&m->ram[addr], addr); }

static bool memory_peek(const rl_a8_machine *m, uint16_t addr, bool antic, uint8_t *out)
{
/// coverage: a8/registers bank.os bank.basic bank.selftest bank.game bank.ext_cpu bank.ext_antic bank.ext_select
    if (addr < 0x8000u) {
        if (m->selftest_on && addr >= 0x5000u && addr < 0x5800u) {
            *out = m->cfg.os ? m->cfg.os[0x1000u + (addr - 0x5000u)] : 0xFF;
            return true;
        }
        int bank = antic ? m->antic_bank : m->cpu_bank;
        const uint8_t *p = bank_ptr((rl_a8_machine *)m, addr, bank);
        if (!p)
            return false;
        *out = *p;
        return true;
    }
    if (addr < 0xC000u) {
        if (rl_a8_cart_drives(&m->cart, addr)) {
            *out = rl_a8_cart_peek(&m->cart, addr, open_bus(m));
            return true;
        }
        if (addr >= 0xA000u && m->basic_on) {
            *out = m->cfg.basic[addr - 0xA000u];
            return true;
        }
        if (addr >= 0xA000u && m->game_on) {
            *out = m->cfg.game[addr - 0xA000u];
            return true;
        }
        if (!in_ram(m, addr))
            return false;
        *out = ram_byte(m, addr);
        return true;
    }
    if (addr < 0xD000u) {
        if (!is_xl(m))
            return false;
        *out = m->os_on ? os_byte(m, addr) : ram_byte(m, addr);
        return true;
    }
    if (addr < 0xD800u)
        return false;
    *out = (m->os_on || !is_xl(m)) ? os_byte(m, addr) : ram_byte(m, addr);
    return true;
}

uint8_t rl_a8_peek(const rl_a8_machine *m, uint16_t addr)
{
    uint8_t v;
    if (addr >= 0xD000u && addr < 0xD800u)
        return 0xFF;
    return memory_peek(m, addr, false, &v) ? v : open_bus(m);
}

uint8_t rl_a8_antic_peek(const rl_a8_machine *m, uint16_t addr)
{
    uint8_t v;
    if (addr >= 0xD000u && addr < 0xD800u)
        return 0xFF;
    return memory_peek(m, addr, true, &v) ? v : open_bus(m);
}

static uint8_t antic_dma(void *user, uint16_t addr, uint64_t cycle)
{
    (void)cycle;
    return rl_a8_antic_peek((const rl_a8_machine *)user, addr);
}

static void on_nmi(void *user, uint64_t cycle)
{
    rl_a8_machine *m = user;
    if (!m->nmi) {
        m->nmi = true;
        m->nmi_cycle = cycle;
    }
}

static void irq_edge(rl_a8_machine *m, bool was, uint64_t cycle)
{
    if (!was && (m->pokey_irq || m->pia_irq))
        m->irq_cycle = cycle;
}

static void on_pokey_irq(void *user, bool asserted, uint64_t cycle)
{
    rl_a8_machine *m = user;
    bool was = m->pokey_irq || m->pia_irq;
    m->pokey_irq = asserted;
    irq_edge(m, was, cycle);
}

static bool on_key(void *user, uint8_t code, bool *kr2, uint64_t cycle)
{
    (void)cycle;
    const rl_a8_machine *m = user;
    code &= 0x3Fu;
    *kr2 = (code == 0x00u && m->control) || (code == 0x10u && m->shift) || (code == 0x30u && m->brk);
    return m->keys[code];
}

static uint8_t on_pot(void *user, unsigned index, uint64_t cycle)
{
    (void)cycle;
    const rl_a8_machine *m = user;
    if (index >= 8 || (is_xl(m) && index >= 4))
        return RL_POKEY_POT_OPEN;
    return m->pot[index];
}

static void on_serial(void *user, uint8_t byte, uint64_t done)
{
    rl_a8_sio_serial_out(&((rl_a8_machine *)user)->sio, byte, done);
}

static void on_pia_irq(void *user, bool asserted, uint64_t cycle)
{
    rl_a8_machine *m = user;
    bool was = m->pokey_irq || m->pia_irq;
    m->pia_irq = asserted;
    irq_edge(m, was, cycle);
}

static void on_ca2(void *user, bool level, uint64_t cycle)
{
    rl_a8_sio_motor_line(&((rl_a8_machine *)user)->sio, level, cycle);
}

static void on_cb2(void *user, bool level, uint64_t cycle)
{
    rl_a8_sio_command_line(&((rl_a8_machine *)user)->sio, level, cycle);
}

static void on_portb(void *user, uint8_t lines, uint64_t cycle)
{
    (void)cycle;
    rl_a8_machine *m = user;
    if (!is_xl(m)) {
        m->os_on = true;
        m->basic_on = m->selftest_on = m->game_on = false;
        m->cpu_bank = m->antic_bank = -1;
        return;
    }
    m->os_on = (lines & 0x01u) != 0;
    m->basic_on = !(lines & 0x02u) && m->cfg.model != RL_A8_1200XL && m->cfg.basic;
    m->selftest_on = !(lines & 0x80u) && m->os_on;
    m->game_on = m->cfg.model == RL_A8_XEGS && !(lines & 0x40u) && m->cfg.game;
    m->cpu_bank = m->antic_bank = -1;
    if (m->cfg.model == RL_A8_130XE) {
        int bank = (lines >> 2) & 3;
        if (!(lines & 0x10u))
            m->cpu_bank = bank;
        if (!(lines & 0x20u))
            m->antic_bank = bank;
    }
    rl_a8_remap(m);
}

void rl_a8_update_inputs(rl_a8_machine *m, uint64_t cycle)
{
    uint8_t pb = m->paddle_buttons;
    uint8_t low_a = (uint8_t)((m->stick[0] & 0x0Fu) | ((m->stick[1] & 0x0Fu) << 4));
    uint8_t low_b = (uint8_t)((m->stick[2] & 0x0Fu) | ((m->stick[3] & 0x0Fu) << 4));
    static const uint8_t paddle_bit[4] = { 0x04u, 0x08u, 0x40u, 0x80u };
    for (unsigned i = 0; i < 4; i++) {
        if (pb & (1u << i))
            low_a |= paddle_bit[i];
        if (pb & (1u << (i + 4)))
            low_b |= paddle_bit[i];
    }
    rl_a8_pia_set_input(&m->pia, 0, (uint8_t)~low_a, cycle);
    rl_a8_pia_set_input(&m->pia, 1, is_xl(m) ? 0xFFu : (uint8_t)~low_b, cycle);
    for (unsigned i = 0; i < 4; i++) {
        bool pressed = m->trigger[i];
        if (is_xl(m) && i == 2)
            pressed = false;
        if (is_xl(m) && i == 3)
            pressed = !rl_a8_cart_rd5(&m->cart);
        if (m->gtia.s.trig_pin[i] != pressed)
            rl_gtia_set_trigger(&m->gtia, cycle, i, pressed);
    }
}

static uint32_t stock_ram(rl_a8_model model)
{
    switch (model) {
    case RL_A8_400:
    case RL_A8_600XL:
        return 16;
    case RL_A8_800:
        return 48;
    default:
        return 64;
    }
}

bool rl_a8_power_on(rl_a8_machine *m, const rl_a8_config *cfg)
{
    bool xl = rl_a8_model_is_xl(cfg->model);
    if (cfg->os && cfg->os_size != (xl ? 0x4000u : 0x2800u))
        return false;
    uint32_t kib = cfg->ram_kib ? cfg->ram_kib : stock_ram(cfg->model);
    if (!xl && (kib < 8 || kib > 48 || kib % 8))
        return false;
    if (cfg->model == RL_A8_600XL && kib != 16 && kib != 64)
        return false;
    if (xl && cfg->model != RL_A8_600XL)
        kib = 64;
    memset(m, 0, sizeof *m);
    m->cfg = *cfg;
    m->ram_size = kib * 1024u;
    m->bus = 0xFF;
    for (unsigned i = 0; i < 8; i++)
        m->pot[i] = RL_POKEY_POT_OPEN;
    rl_a8_cart_eject(&m->cart);
    rl_antic_bus ab = { m, antic_dma, on_nmi };
    rl_antic_reset(&m->antic, cfg->region, &ab, &m->gtia);
    rl_gtia_reset(&m->gtia, cfg->ctia ? RL_GTIA_KIND_CTIA : RL_GTIA_KIND_GTIA, cfg->region, &m->antic);
    rl_pokey_bus pb = { m, on_pokey_irq, on_key, on_pot, on_serial };
    rl_pokey_reset(&m->pokey[0], &pb);
    rl_pokey_bus pb2 = { m, NULL, NULL, NULL, NULL };
    rl_pokey_reset(&m->pokey[1], &pb2);
    rl_a8_sio_reset(&m->sio, &m->pokey[0], cfg->region);
    rl_a8_pia_bus ib = { m, on_pia_irq, on_ca2, on_cb2, on_portb };
    rl_a8_pia_reset(&m->pia, &ib, 0);
    rl_a8_update_inputs(m, 0);
    return true;
}

bool rl_a8_insert_cart(rl_a8_machine *m, uint32_t type, const uint8_t *rom, size_t size, uint64_t cycle)
{
    bool ok = rl_a8_cart_insert(&m->cart, type, rom, size);
    rl_a8_update_inputs(m, cycle);
    rl_a8_remap(m);
    return ok;
}

void rl_a8_eject_cart(rl_a8_machine *m, uint64_t cycle)
{
    rl_a8_cart_eject(&m->cart);
    rl_a8_update_inputs(m, cycle);
    rl_a8_remap(m);
}

bool rl_a8_reset_key(rl_a8_machine *m, uint64_t cycle)
{
    if (!is_xl(m)) {
        rl_antic_reset_key(&m->antic, cycle);
        return false;
    }
    rl_antic_write(&m->antic, cycle, RL_ANTIC_NMIEN, 0);
    rl_a8_pia_reset(&m->pia, NULL, cycle);
    rl_a8_update_inputs(m, cycle);
    rl_a8_remap(m);
    return true;
}

static rl_pokey *pokey_at(rl_a8_machine *m, uint16_t addr)
{
    return (m->cfg.stereo && (addr & 0x10u)) ? &m->pokey[1] : &m->pokey[0];
}

uint8_t rl_a8_read(rl_a8_machine *m, uint16_t addr, uint64_t cycle)
{
    uint8_t v;
    rl_a8_sio_catch_up(&m->sio, cycle);
    switch (addr >> 8) {
    case 0xD0:
/// coverage: a8/registers 0xD000.r 0xD001.r 0xD002.r 0xD003.r 0xD004.r 0xD005.r 0xD006.r 0xD007.r 0xD008.r 0xD009.r 0xD00A.r 0xD00B.r 0xD00C.r 0xD00D.r 0xD00E.r 0xD00F.r 0xD010.r 0xD011.r 0xD012.r 0xD013.r 0xD014.r 0xD01F.r
        v = rl_gtia_read(&m->gtia, cycle, (uint8_t)(addr & 0x1Fu), m->bus);
        break;
    case 0xD2:
/// coverage: a8/registers 0xD200.r 0xD201.r 0xD202.r 0xD203.r 0xD204.r 0xD205.r 0xD206.r 0xD207.r 0xD208.r 0xD209.r 0xD20A.r 0xD20D.r 0xD20E.r 0xD20F.r
        v = rl_pokey_read(pokey_at(m, addr), cycle, (uint8_t)(addr & 0x0Fu));
        break;
    case 0xD3:
/// coverage: a8/registers 0xD300.r 0xD301.r 0xD302.r 0xD303.r
        v = rl_a8_pia_read(&m->pia, (uint8_t)addr, cycle);
        break;
    case 0xD4:
/// coverage: a8/registers 0xD40B.r 0xD40C.r 0xD40D.r 0xD40F.r
        v = rl_antic_read(&m->antic, cycle, (uint8_t)(addr & 0x0Fu), m->bus);
        break;
    case 0xD5: {
/// coverage: a8/registers 0xD500.r
        bool rd5 = rl_a8_cart_rd5(&m->cart);
        v = rl_a8_cart_cctl_read(&m->cart, (uint8_t)addr, open_bus(m));
        if (rd5 != rl_a8_cart_rd5(&m->cart))
            rl_a8_update_inputs(m, cycle);
        rl_a8_remap(m);
        break;
    }
    case 0xD1:
    case 0xD6:
    case 0xD7:
        v = open_bus(m);
        break;
    default:
        if (addr >= 0x8000u && addr < 0xC000u && rl_a8_cart_drives(&m->cart, addr)) {
            bool rd5 = rl_a8_cart_rd5(&m->cart);
            v = rl_a8_cart_read(&m->cart, addr, open_bus(m));
            if (rd5 != rl_a8_cart_rd5(&m->cart))
                rl_a8_update_inputs(m, cycle);
            rl_a8_remap(m);
        } else if (!memory_peek(m, addr, false, &v)) {
            v = open_bus(m);
        }
        break;
    }
    m->bus = v;
    return v;
}

static void memory_write(rl_a8_machine *m, uint16_t addr, uint8_t v)
{
    if (addr < 0x8000u) {
        if (m->selftest_on && addr >= 0x5000u && addr < 0x5800u)
            return;
        uint8_t *p = bank_ptr(m, addr, m->cpu_bank);
        if (p)
            *p = v;
        return;
    }
    if (addr < 0xC000u) {
        if (rl_a8_cart_drives(&m->cart, addr)) {
            rl_a8_cart_write(&m->cart, addr, v);
            rl_a8_remap(m);
            return;
        }
        if (addr >= 0xA000u && (m->basic_on || m->game_on))
            return;
        if (in_ram(m, addr))
            *live(m, &m->ram[addr], addr) = v;
        return;
    }
    if (!is_xl(m) || m->os_on)
        return;
    if (addr < 0xD000u || addr >= 0xD800u)
        *live(m, &m->ram[addr], addr) = v;
}

uint32_t rl_a8_write(rl_a8_machine *m, uint16_t addr, uint8_t v, uint64_t cycle)
{
    uint32_t wait = 0;
    rl_a8_sio_catch_up(&m->sio, cycle);
    m->bus = v;
    switch (addr >> 8) {
    case 0xD0:
/// coverage: a8/registers 0xD000.w 0xD001.w 0xD002.w 0xD003.w 0xD004.w 0xD005.w 0xD006.w 0xD007.w 0xD008.w 0xD009.w 0xD00A.w 0xD00B.w 0xD00C.w 0xD00D.w 0xD00E.w 0xD00F.w 0xD010.w 0xD011.w 0xD012.w 0xD013.w 0xD014.w 0xD015.w 0xD016.w 0xD017.w 0xD018.w 0xD019.w 0xD01A.w 0xD01B.w 0xD01C.w 0xD01D.w 0xD01E.w 0xD01F.w
        rl_gtia_write(&m->gtia, cycle, (uint8_t)(addr & 0x1Fu), v);
        if ((addr & 0x1Fu) == RL_GTIA_CONSOL)
            rl_pokey_set_speaker(&m->pokey[0], cycle, (rl_gtia_consol_out(&m->gtia) & 0x08u) != 0);
        break;
    case 0xD2:
/// coverage: a8/registers 0xD200.w 0xD201.w 0xD202.w 0xD203.w 0xD204.w 0xD205.w 0xD206.w 0xD207.w 0xD208.w 0xD209.w 0xD20A.w 0xD20B.w 0xD20D.w 0xD20E.w 0xD20F.w
        rl_pokey_write(pokey_at(m, addr), cycle, (uint8_t)(addr & 0x0Fu), v);
        break;
    case 0xD3:
/// coverage: a8/registers 0xD300.w 0xD301.w 0xD302.w 0xD303.w
        rl_pokey_catch_up(&m->pokey[0], cycle);
        rl_a8_pia_write(&m->pia, (uint8_t)addr, v, cycle);
        break;
    case 0xD4:
/// coverage: a8/registers 0xD400.w 0xD401.w 0xD402.w 0xD403.w 0xD404.w 0xD405.w 0xD407.w 0xD409.w 0xD40A.w 0xD40E.w 0xD40F.w
        wait = rl_antic_write(&m->antic, cycle, (uint8_t)(addr & 0x0Fu), v);
        break;
    case 0xD5: {
/// coverage: a8/registers 0xD500.w
        bool rd5 = rl_a8_cart_rd5(&m->cart);
        rl_a8_cart_cctl_write(&m->cart, (uint8_t)addr, v);
        if (rd5 != rl_a8_cart_rd5(&m->cart))
            rl_a8_update_inputs(m, cycle);
        rl_a8_remap(m);
        break;
    }
    case 0xD1:
    case 0xD6:
    case 0xD7:
        break;
    default:
        memory_write(m, addr, v);
        break;
    }
    return wait;
}

uint64_t rl_a8_cpu_after(rl_a8_machine *m, uint64_t cycle, uint32_t n) { return rl_antic_cpu_after(&m->antic, cycle, n); }

void rl_a8_run_to(rl_a8_machine *m, uint64_t cycle)
{
    rl_a8_sio_catch_up(&m->sio, cycle);
    rl_gtia_catch_up(&m->gtia, cycle);
    rl_pokey_catch_up(&m->pokey[0], cycle);
    if (m->cfg.stereo)
        rl_pokey_catch_up(&m->pokey[1], cycle);
}

bool rl_a8_irq(rl_a8_machine *m, uint64_t cycle)
{
    rl_a8_sio_catch_up(&m->sio, cycle);
    rl_pokey_catch_up(&m->pokey[0], cycle);
    return m->pokey_irq || m->pia_irq;
}

bool rl_a8_take_nmi(rl_a8_machine *m, uint64_t cycle)
{
    rl_antic_catch_up(&m->antic, cycle);
    if (!m->nmi || m->nmi_cycle > cycle)
        return false;
    m->nmi = false;
    return true;
}

uint64_t rl_a8_next_event(rl_a8_machine *m, uint64_t cycle)
{
    uint64_t next = rl_antic_next_nmi(&m->antic, cycle);
    uint64_t irq = rl_pokey_next_irq(&m->pokey[0], cycle);
    uint64_t sio = rl_a8_sio_next(&m->sio);
    if (irq < next)
        next = irq;
    if (sio < next)
        next = sio < cycle ? cycle : sio;
    return next;
}

size_t rl_a8_audio(rl_a8_machine *m, rl_atari_audio *a, uint64_t cycle, int16_t *out, size_t max)
{
    rl_pokey *chips[2] = { &m->pokey[0], &m->pokey[1] };
    rl_a8_sio_catch_up(&m->sio, cycle);
    return rl_atari_audio_take(a, chips, cycle, out, max);
}

static rl_a8_source rom_source(const rl_a8_machine *m, uint32_t at, uint32_t *off)
{
    *off = at;
    return m->cfg.os ? RL_A8_SRC_OS : RL_A8_SRC_FF;
}

rl_a8_source rl_a8_code_source(const rl_a8_machine *m, uint16_t addr, uint32_t *off)
{
    *off = addr;
    if (addr < 0x8000u) {
        if (m->selftest_on && addr >= 0x5000u && addr < 0x5800u)
            return rom_source(m, 0x1000u + (addr - 0x5000u), off);
        if (m->cpu_bank >= 0 && addr >= 0x4000u) {
            *off = (uint32_t)m->cpu_bank * 0x4000u + (addr - 0x4000u);
            return RL_A8_SRC_XRAM;
        }
        return in_ram(m, addr) ? RL_A8_SRC_RAM : RL_A8_SRC_NONE;
    }
    if (addr < 0xC000u) {
        if (rl_a8_cart_drives(&m->cart, addr)) {
            unsigned i = (addr - 0x8000u) >> 12;
            int32_t slot = m->cart.s.slot[i];
            size_t at = slot < 0 ? 0 : (size_t)slot + (addr & m->cart.s.mask[i]);
            if (slot < 0 || at >= m->cart.size)
                return RL_A8_SRC_FF;
            *off = (uint32_t)at;
            return RL_A8_SRC_CART;
        }
        if (addr >= 0xA000u && (m->basic_on || m->game_on)) {
            *off = addr - 0xA000u;
            return m->basic_on ? RL_A8_SRC_BASIC : RL_A8_SRC_GAME;
        }
        return in_ram(m, addr) ? RL_A8_SRC_RAM : RL_A8_SRC_NONE;
    }
    if (addr >= 0xD000u && addr < 0xD800u)
        return RL_A8_SRC_IO;
    if (addr < 0xD000u && !is_xl(m))
        return RL_A8_SRC_NONE;
    if (m->os_on || !is_xl(m))
        return rom_source(m, is_xl(m) ? addr - 0xC000u : addr - 0xD800u, off);
    return RL_A8_SRC_RAM;
}

static rl_a8_page page_of(const rl_a8_machine *m, unsigned p)
{
    uint16_t addr = (uint16_t)(p << RL_A8_PAGE_SHIFT);
    uint32_t off;
    rl_a8_page pg = { (uint8_t)rl_a8_code_source(m, addr, &off), 0xFFFFu, off };
    if (pg.src == RL_A8_SRC_CART)
        pg.mask = m->cart.s.mask[(addr - 0x8000u) >> 12];
    return pg;
}

static uint8_t *store_of(rl_a8_machine *m, const rl_a8_page *pg)
{
    if (pg->src == RL_A8_SRC_RAM)
        return &m->ram[pg->off];
    if (pg->src == RL_A8_SRC_XRAM)
        return &m->xram[pg->off];
    return NULL;
}

static void load_page(rl_a8_machine *m, unsigned p, const rl_a8_page *pg)
{
    uint8_t *w = &m->win[p << RL_A8_PAGE_SHIFT];
    uint8_t *store = store_of(m, pg);
    m->shown[p] = store;
    if (store) {
        memcpy(w, store, PAGE_SIZE);
        return;
    }
    for (uint32_t i = 0; i < PAGE_SIZE; i++) {
        uint16_t addr = (uint16_t)((p << RL_A8_PAGE_SHIFT) + i);
        switch (pg->src) {
        case RL_A8_SRC_OS:
            w[i] = m->cfg.os[pg->off + i];
            break;
        case RL_A8_SRC_BASIC:
            w[i] = m->cfg.basic[pg->off + i];
            break;
        case RL_A8_SRC_GAME:
            w[i] = m->cfg.game[pg->off + i];
            break;
        case RL_A8_SRC_CART:
            w[i] = rl_a8_cart_peek(&m->cart, addr, 0xFF);
            break;
        default:
            w[i] = 0xFF;
            break;
        }
    }
}

static bool same_page(const rl_a8_page *a, const rl_a8_page *b)
{
    return a->src == b->src && a->off == b->off && a->mask == b->mask;
}

void rl_a8_remap(rl_a8_machine *m)
{
    if (!m->win)
        return;
    for (unsigned p = 0; p < RL_A8_PAGES; p++) {
        rl_a8_page pg = page_of(m, p);
        if (same_page(&pg, &m->page[p]))
            continue;
        if (m->shown[p])
            memcpy(m->shown[p], &m->win[p << RL_A8_PAGE_SHIFT], PAGE_SIZE);
        load_page(m, p, &pg);
        m->page[p] = pg;
        m->map_gen++;
    }
}

void rl_a8_window_flush(rl_a8_machine *m)
{
    if (!m->win)
        return;
    for (unsigned p = 0; p < RL_A8_PAGES; p++)
        if (m->shown[p])
            memcpy(m->shown[p], &m->win[p << RL_A8_PAGE_SHIFT], PAGE_SIZE);
}

void rl_a8_window(rl_a8_machine *m, uint8_t *win)
{
    rl_a8_window_flush(m);
    memset(m->shown, 0, sizeof m->shown);
    m->win = win;
    for (unsigned p = 0; p < RL_A8_PAGES; p++)
        m->page[p] = (rl_a8_page){ 0xFF, 0, 0 };
    rl_a8_remap(m);
}

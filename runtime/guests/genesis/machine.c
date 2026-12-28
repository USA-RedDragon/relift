/** @file machine.c
 * @brief Both CPUs and the VDP on a shared timeline. The bus owns the maps
 * and charges waits in master clocks (bus.h); the VDP owns slot timing and
 * advances the issuing CPU's access through FIFO waits and DMA (vdp.h).
 */
#include "machine_internal.h"
#include "m68k.h"
#include "md_main.h"

#include <stdlib.h>
#include <string.h>

uint64_t md_machine_master_of(const md_machine *m, uint64_t tick) { return tick / m->ticks_per_master; }

void md_machine_finish(md_machine *m, int result)
{
    const md_machine_expansion *x = m->state->cfg.expansion;
    rl_sched_cpu *cpu = rl_sched_current(m->sched);
    m->state->result = result;
    if (x && x->stop)
        x->stop(x->opaque);
    if (cpu != m->z80_cpu)
        rl_sched_leave(m->z80_cpu);
    if (cpu != m->main_cpu)
        rl_sched_leave(m->main_cpu);
    rl_sched_leave(cpu);
}

static void mix(md_machine *m, uint64_t now)
{
    md_state *s = m->state;
    s->samples += md_audio_take(&s->audio, &s->psg, &s->ym, now,
                                s->pcm + 2 * s->samples, sizeof s->pcm / (2 * sizeof *s->pcm) - s->samples);
    s->last_audio = now;
}

static void frame(void *opaque)
{
    md_machine *m = opaque;
    md_state *s = m->state;
    mix(m, m->vdp.clock);
    const md_machine_expansion *x = s->cfg.expansion;
    if (x && x->mix_audio)
        x->mix_audio(x->opaque, m->vdp.clock, s->pcm, s->samples);
    if (s->cfg.frame && s->cfg.frame(s->cfg.user, m, s->pcm, s->samples))
        md_machine_finish(m, 0);
    s->samples = 0;
}

static void update_io_irq(md_machine *m, uint64_t now);

static void video(rl_sched *sched, rl_event *event, uint64_t when)
{
    md_machine *m = event->opaque;
    uint64_t now = md_machine_master_of(m, when);
    md_vdp_run(&m->vdp, now);
    update_io_irq(m, now);
    if (m->vdp.clock >= m->state->last_audio + SMS_PSG_BUF / 2 * SMS_PSG_DIV * m->bus.z80_div)
        mix(m, m->vdp.clock);
    rl_sched_post(sched, event, md_vdp_next_event(&m->vdp) * m->ticks_per_master);
}

static void irq(void *opaque, uint32_t level)
{
    md_machine *m = opaque;
    if (level < 2 && (m->state->irq2 || (m->vdp.irq.ext_enable && m->port_irq)))
        level = 2;
    rl_m68k_irq(m->state->main_thread->ctx, level, RL_M68K_AUTOVECTOR);
}

static bool sample_io_irq(md_machine *m, uint64_t now)
{
    if (now > m->io_clock)
        m->io_clock = now;
    bool pending = md_io_irq_at(&m->io, m->io_clock);
    bool changed = pending != m->port_irq;
    m->port_irq = pending;
    return changed;
}

static void update_io_irq(md_machine *m, uint64_t now)
{
    if (sample_io_irq(m, now) && m->vdp.irq.ext_enable)
        irq(m, md_vdp_irq_level(&m->vdp));
}

void md_machine_irq2(md_machine *m)
{
    m->state->irq2 = true;
    irq(m, md_vdp_irq_level(&m->vdp));
}

static uint32_t ack(void *opaque, uint32_t level)
{
    md_machine *m = opaque;
    if (level == 2) {
        m->state->irq2 = false;
        if (m->vdp.irq.ext_enable) {
            md_io_ack_external(&m->io);
            sample_io_irq(m, m->io_clock);
        }
    }
    md_vdp_ack(&m->vdp, level);
    irq(m, md_vdp_irq_level(&m->vdp));
    return RL_M68K_AUTOVECTOR;
}

static void zint(void *opaque, bool line)
{
    md_machine *m = opaque;
    m->state->zint = line;
    if (line) {
        if (md_machine_z80_runs(m))
            rl_sched_stall(m->z80_cpu, rl_sched_cycles_to_inline(m->z80_cpu, m->vdp.clock * m->ticks_per_master));
        rl_sched_raise(m->sched, MD_Z80_INT);
    } else {
        rl_sched_lower(m->sched, MD_Z80_INT);
    }
}

static uint16_t dma(void *opaque, uint64_t now, uint32_t addr)
{
    md_machine *m = opaque;
    if (md_bus_page_kind(&m->bus, addr) == MD_PAGE_VDP)
        return m->bus.open_bus;
    return md_bus_read16(&m->bus, now, addr);
}

static void wait_port(md_machine *m, uint64_t start, uint64_t end)
{
    if (end <= start)
        return;
    if (rl_sched_current(m->sched) == m->z80_cpu)
        m->bus.z80_wait += (uint32_t)((end - start + m->bus.z80_div - 1) / m->bus.z80_div);
    else
        m->bus.m68k_wait += end - start;
}

static uint16_t vread(void *opaque, uint64_t now, uint32_t port, bool upper, bool lower, uint16_t open)
{
    (void)upper;
    (void)lower;
    md_machine *m = opaque;
    uint64_t start = now;
    uint16_t value = md_vdp_read(&m->vdp, &now, port, open);
    wait_port(m, start, now);
    return value;
}

static void vwrite(void *opaque, uint64_t now, uint32_t port, bool upper, bool lower, uint16_t data)
{
    (void)upper;
    md_machine *m = opaque;
    if (port >= 0x10 && port < 0x18) {
        if (lower)
            sms_psg_write(&m->state->psg, md_audio_zclk(&m->state->audio, now), (uint8_t)data);
        return;
    }
    uint64_t start = now;
    bool ie2 = m->vdp.irq.ext_enable;
    md_vdp_write(&m->vdp, &now, port, data);
    if (ie2 != m->vdp.irq.ext_enable) {
        sample_io_irq(m, now);
        irq(m, md_vdp_irq_level(&m->vdp));
    }
    if (port >= 0x1c && m->vdp.test_address == 0) {
        sms_psg *p = &m->state->psg;
        sms_psg_catch_up(p, md_audio_zclk(&m->state->audio, now));
        p->s.force_volume = data & 0x200u ? (uint8_t)(1u + ((data >> 10) & 3u)) : 0;
    }
    if (port >= 0x1c && m->vdp.test_address == 1) {
        uint8_t div = data & 1u ? MD_M68K_DIV : MD_Z80_DIV;
        if (div != m->bus.z80_div) {
            mix(m, now);
            md_audio *a = &m->state->audio;
            a->epoch_zclk = md_audio_zclk(a, now);
            a->epoch_master = now;
            a->zclk_div = m->bus.z80_div = div;
            rl_sched_set_ratio(m->z80_cpu, (uint32_t)m->ticks_per_master * div);
        }
    }
    if (port >= 4 && port < 8 && now > start)
        m->bus.dma_until = now;
    wait_port(m, start, now);
    uint64_t next = md_vdp_next_event(&m->vdp) * m->ticks_per_master;
    if (next < m->state->video.when)
        rl_sched_post(m->sched, &m->state->video, next);
}

static uint8_t ym_read(void *opaque, uint64_t now, uint32_t port)
{
    md_machine *m = opaque;
    return md_ym_read(&m->state->ym, now, port);
}

static void ym_write(void *opaque, uint64_t now, uint32_t port, uint8_t data)
{
    md_machine *m = opaque;
    md_ym_write(&m->state->ym, now, port, data);
}

static uint8_t io_read(void *opaque, uint64_t now, uint32_t reg)
{
    md_machine *m = opaque;
    uint8_t data = md_io_read(&m->io, now, reg);
    update_io_irq(m, now);
    return data;
}

static void io_write(void *opaque, uint64_t now, uint32_t reg, uint8_t data)
{
    md_machine *m = opaque;
    md_io_write(&m->io, now, reg, data);
    update_io_irq(m, now);
}

static void release(md_machine *m, uint64_t tick)
{
    if (md_machine_z80_runs(m)) {
        m->state->release = tick;
        rl_sched_raise(m->sched, MD_Z80_RUN);
    } else {
        rl_sched_break(m->z80_cpu);
    }
}

static void request(rl_sched *sched, rl_event *event, uint64_t when)
{
    (void)sched;
    md_machine *m = event->opaque;
    md_bus_z80_step(&m->bus);
    release(m, when);
}

static void restart(void *opaque, uint64_t now)
{
    md_machine *m = opaque;
    md_ym_catch_up(&m->state->ym, now);
    md_ym_restart(&m->state->ym);
    m->state->restart = true;
    rl_sched_raise(m->sched, MD_Z80_RESET);
    release(m, now * m->ticks_per_master);
}

static void reset_pins(md_machine *m, bool mres, bool vres)
{
    const md_cart_reset *pins = m->bus.cart.reset;
    if (pins && pins->changed)
        pins->changed(pins->opaque, mres, vres);
}

static void update_vres(md_machine *m, bool previously_asserted)
{
    bool asserted = md_machine_vres(m);
    if (asserted == previously_asserted)
        return;
    if (asserted) {
        m->state->main_reset = true;
        rl_sched_lower(m->sched, MD_MAIN_RESET);
        rl_sched_break(m->main_cpu);
        restart(m, md_machine_master_of(m, rl_sched_time(m->sched)));
    } else {
        rl_sched_raise(m->sched, MD_MAIN_RESET);
        release(m, rl_sched_time(m->sched));
    }
    reset_pins(m, false, asserted);
}

void md_machine_reset_button(md_machine *m, bool pressed)
{
    bool prev = md_machine_vres(m);
    m->state->reset_button = pressed;
    update_vres(m, prev);
}

void md_machine_cart_vres(md_machine *m, bool asserted)
{
    bool prev = md_machine_vres(m);
    m->state->cart_vres = asserted;
    update_vres(m, prev);
}

static uint8_t main_reset_requested(void *opaque)
{
    md_machine *m = opaque;
    if (!m->state->main_reset)
        return false;
    while (md_machine_vres(m)) {
        rl_sched_set_mask(m->main_cpu, 1ull << MD_MAIN_RESET);
        if (!rl_sched_halt(m->main_cpu))
            return false;
    }
    m->state->main_reset = false;
    rl_sched_lower(m->sched, MD_MAIN_RESET);
    return true;
}

void md_machine_charge(md_machine *m)
{
    if (m->bus.m68k_wait) {
        rl_sched_stall(m->main_cpu, (m->bus.m68k_wait + MD_M68K_DIV - 1) / MD_M68K_DIV);
        m->bus.m68k_wait = 0;
    }
}

static uint64_t main_now(md_machine *m)
{
    rl_sched_order(m->main_cpu);
    return md_machine_master_of(m, rl_sched_now(m->main_cpu));
}

static bool needs_external_dtack(uint32_t addr)
{
    return (addr >= 0x800000u && addr <= 0x9fffffu) || (addr >= 0xa15000u && addr <= 0xa15fffu) ||
           (addr >= 0xb00000u && addr <= 0xbfffffu);
}

static void wait_for_dtack(md_machine *m, uint32_t a, const char *access)
{
    const rl_ctx *c = m->state->main_thread->ctx;
    rl_log(RL_LOG_WARN, "genesis", "68000 waiting for cartridge /DTACK: %s at 0x%06x (dispatch PC 0x%06llx)",
           access, (unsigned)(a & 0xffffffu), (unsigned long long)c->pc);
    rl_sched_set_mask(m->main_cpu, 0);
    (void)rl_sched_halt(m->main_cpu);
    md_machine_finish(m, 1);
}

static uint16_t main_read_cycle(md_machine *m, uint64_t now, uint32_t a, bool upper, bool lower, const char *access)
{
    uint32_t addr = a & 0xfffffeu;
    if (!needs_external_dtack(addr))
        return md_bus_read(&m->bus, now, addr, upper, lower);
    const md_cart_decode *d = m->bus.cart.decode;
    uint16_t data = m->bus.open_bus;
    if (!d || !d->read || !d->read(d->opaque, now, addr, upper, lower, &data))
        wait_for_dtack(m, a, access);
    return data;
}

static void main_write_cycle(md_machine *m, uint64_t now, uint32_t a, bool upper, bool lower, uint16_t data,
                             const char *access)
{
    uint32_t addr = a & 0xfffffeu;
    if (!needs_external_dtack(addr)) {
        md_bus_write(&m->bus, now, addr, upper, lower, data);
        return;
    }
    const md_cart_decode *d = m->bus.cart.decode;
    if (!d || !d->write || !d->write(d->opaque, now, addr, upper, lower, data))
        wait_for_dtack(m, a, access);
}

uint64_t md_main_read(rl_ctx *c, uint8_t *mem, uint64_t addr, uint32_t size)
{
    (void)mem;
    md_machine *m = c->ints->opaque;
    uint64_t now = main_now(m);
    uint32_t a = (uint32_t)addr & 0xffffff;
    uint64_t value = 0;
    if (size == 1) {
        bool odd = (a & 1u) != 0;
        uint16_t word = main_read_cycle(m, now, a, !odd, odd, "read");
        value = odd ? (uint8_t)word : (uint8_t)(word >> 8);
    }
    if (size > 1)
        for (uint32_t i = 0; i < size; i += 2) {
            uint16_t word = main_read_cycle(m, now, a + i, true, true, "read");
            value |= (uint64_t)((word >> 8) | (word & 255u) << 8) << (8u * i);
        }
    md_machine_charge(m);
    return value;
}

static uint8_t tas(void *opaque, uint32_t addr)
{
    md_machine *m = opaque;
    uint64_t now = main_now(m);
    bool write_back = m->state->cfg.model3_va2;
    uint8_t value;
    if (needs_external_dtack(addr & 0xfffffeu)) {
        bool odd = (addr & 1u) != 0;
        uint16_t word = main_read_cycle(m, now, addr, !odd, odd, "TAS read");
        value = odd ? (uint8_t)word : (uint8_t)(word >> 8);
        if (write_back)
            main_write_cycle(m, now, addr, !odd, odd, (uint16_t)((value | 0x80u) * 0x0101u), "TAS write");
    } else {
        value = md_bus_tas(&m->bus, now, addr, write_back);
    }
    md_machine_charge(m);
    return value;
}

void md_main_write(rl_ctx *c, uint8_t *mem, uint64_t addr, uint32_t size, uint64_t value)
{
    md_machine *m = c->ints->opaque;
    uint64_t now = main_now(m);
    uint32_t a = (uint32_t)addr & 0xffffff;
    bool req = m->bus.z80_busreq, reset = m->bus.z80_res;
    if (size == 1) {
        bool odd = (a & 1u) != 0;
        main_write_cycle(m, now, a, !odd, odd, (uint16_t)((uint8_t)value * 0x0101u), "write");
    } else {
        for (uint32_t i = 0; i < size; i += 2) {
            uint16_t word = (uint16_t)(value >> (8u * i));
            main_write_cycle(m, now, a + i, true, true, (uint16_t)(word >> 8 | word << 8), "write");
        }
    }
    if (req != m->bus.z80_busreq)
        rl_sched_post(m->sched, &m->state->request, (now / m->bus.z80_div + 1) * m->bus.z80_div * m->ticks_per_master);
    if (reset && !m->bus.z80_res)
        rl_sched_break(m->z80_cpu);
    for (uint32_t i = 0; i < size; i++) {
        uint32_t p = (uint32_t)(addr + i) & 0xffffff;
        if (p >= 0xe00000)
            mem[p] = m->bus.ram[p & 0xffff];
    }
    md_machine_charge(m);
}

static void main_body(rl_sched_cpu *cpu, void *opaque)
{
    md_machine *m = opaque;
    rl_sched_run(cpu);
    rl_ctx *c = m->state->main_thread->ctx;
    int result = rl_m68k_run(c, m->state->mem, RL_M68K_ENTRY);
    if (m->state->cfg.pending_exit_status && result == RL_PENDING && c->pend.kind == RL_PEND_EXIT_PROCESS)
        result = (int)c->pend.code;
    md_machine_finish(m, result);
}

int md_machine_run(md_machine *m)
{
    const md_machine_expansion *x = m->state->cfg.expansion;
    if (rl_sched_spawn(m->main_cpu, main_body, m) || rl_sched_spawn(m->z80_cpu, md_z80_body, m) ||
        (x && x->spawn && x->spawn(x->opaque)) || rl_sched_main(m->sched))
        return -1;
    if (md_cart_save_flush(&m->bus))
        return -1;
    return m->state->result;
}

const rl_ctx *md_machine_main_context(const md_machine *m)
{
    return m && m->state && m->state->main_thread ? m->state->main_thread->ctx : NULL;
}

void md_machine_free(md_machine *m)
{
    md_state *s = m->state;
    if (!s)
        return;
    if (m->sched)
        rl_sched_destroy(m->sched);
    if (s->main_thread)
        rl_thread_free(s->main_thread);
    if (s->z80_thread)
        rl_thread_free(s->z80_thread);
    rl_cpu_table_free(&s->main_table);
    rl_cpu_table_free(&s->z80_table);
    free(s->main_ints);
    free(s->z80_ints);
    free(s->mem);
    free(s->sram);
    free(s);
    m->state = NULL;
}

static uint32_t seed_ram(uint8_t *ram, size_t size, uint32_t seed)
{
    for (size_t i = 0; i < size; i++) {
        seed = seed * 1664525u + 1013904223u;
        ram[i] = (uint8_t)(seed >> 24);
    }
    return seed;
}

int md_machine_init(md_machine *m, const md_machine_config *cfg)
{
    memset(m, 0, sizeof *m);
    md_state *s = m->state = calloc(1, sizeof *s);
    if (!s)
        return -1;
    s->cfg = *cfg;
    const md_machine_expansion *x = cfg->expansion;
    rl_sched_config sc = {.ordered = true};
    m->ticks_per_master = 1;
    if (x && x->sched_config)
        x->sched_config(x->opaque, &sc, &m->ticks_per_master);
    if (!m->ticks_per_master || m->ticks_per_master > UINT32_MAX / MD_Z80_DIV)
        goto fail;
    m->sched = rl_sched_create(&sc);
    if (!m->sched)
        goto fail;
    m->main_cpu = rl_sched_add_cpu(m->sched, (uint32_t)m->ticks_per_master * MD_M68K_DIV);
    m->z80_cpu = rl_sched_add_cpu(m->sched, (uint32_t)m->ticks_per_master * MD_Z80_DIV);
    if (!m->main_cpu || !m->z80_cpu || md_z80_init(m))
        goto fail;
    s->main_ints = malloc(sizeof *s->main_ints);
    s->mem = calloc(1, 1u << 24);
    s->main_thread = rl_thread_alloc();
    if (!s->mem || !s->main_thread || !s->main_ints || rl_cpu_table_build(0, cfg->main_units, cfg->main_count, &s->main_table))
        goto fail;
    *s->main_ints = (rl_m68k_ints){.opaque = m, .ack = ack, .tas = tas, .reset_requested = main_reset_requested,
        .reset_wake_mask = 1ull << MD_MAIN_RESET};
    rl_sched_route(m->sched, MD_MAIN_RESET, rl_sched_index(m->main_cpu));
    rl_dispatch_own(s->main_thread->ctx, s->main_table.table, s->main_table.lo, s->main_table.count);
    if (rl_m68k_attach(m->main_cpu, s->main_thread, s->main_ints))
        goto fail;
    md_cart cart = cfg->cart;
    if (cart.sram_size && !cart.sram) {
        cart.sram = s->sram = malloc(cart.sram_size);
        if (!cart.sram)
            goto fail;
        memset(cart.sram, 0xff, cart.sram_size);
    }
    md_bus_reset(&m->bus, &cart, cfg->tmss);
    if (cfg->ram_seed) {
        uint32_t seed = seed_ram(m->bus.ram, sizeof m->bus.ram, cfg->ram_seed);
        seed_ram(m->bus.zram, sizeof m->bus.zram, seed);
    }
    if (md_cart_save_attach(&m->bus, cfg->save_path))
        goto fail;
    if (x)
        md_bus_set_expansion(&m->bus, &x->exp);
    m->bus.ports = (md_bus_ports){.opaque = m, .vdp_read = vread, .vdp_write = vwrite,
        .ym_read = ym_read, .ym_write = ym_write, .io_read = io_read, .io_write = io_write, .z80_restart = restart};
    uint32_t hz = cfg->pal ? MD_MCLK_PAL : MD_MCLK_NTSC;
    md_io_reset(&m->io, hz, !cfg->japan, cfg->pal, !x, cfg->tmss);
    m->io.no_ext_connector = cfg->model3_va2 || cfg->no_ext_connector;
    md_io_connect(&m->io, 0, MD_IO_PAD6);
    md_io_connect(&m->io, 1, MD_IO_PAD6);
    md_psg_reset(&s->psg);
    md_ym_reset(&s->ym);
    md_audio_init(&s->audio, &s->psg, &s->ym, hz, MD_AUDIO_RATE);
    s->audio.cart = cfg->model3_va2 ? NULL : cart.audio;
    m->vdp.user = m;
    m->vdp.on_frame = frame;
    m->vdp.on_irq = irq;
    m->vdp.on_z80_int = zint;
    m->vdp.dma_read = dma;
    m->vdp.underlay = cfg->model3_va2 ? NULL : cart.underlay;
    md_vdp_reset(&m->vdp, cfg->pal);
    s->request = (rl_event){.fire = request, .opaque = m};
    s->video = (rl_event){.fire = video, .opaque = m};
    rl_sched_post(m->sched, &s->video, md_vdp_next_event(&m->vdp) * m->ticks_per_master);
    if (x && x->bind)
        x->bind(x->opaque, m);
    if (x && x->attach && x->attach(x->opaque, m->sched, m->main_cpu))
        goto fail;
    reset_pins(m, true, true);
    reset_pins(m, false, false);
    return 0;
fail:
    md_machine_free(m);
    return -1;
}

/**
 * @file cpu.c
 * @brief The two SH-2s on one ordered scheduler, as runtime/guests/nds puts
 * its two ARMs on one: each is a scheduler CPU bound to an SH layer thread,
 * with its own SH7604 (runtime/cpus/sh/sh7604) whose IRL inputs the machine
 * drives. The master's IRL carries the SCU's highest unmasked level, with the
 * vector answered by the SCU in the SH7604's external vector mode; the
 * slave's IRL carries the VDP2 blanking requests (V-blank-in at level 6,
 * H-blank-in at level 2, auto-vectors 0x43 and 0x41), each held until the
 * slave takes it or the line ends.
 *
 * The slave waits, out of the order, on the power doorbell line until SMPC
 * SSHON completes; it then starts from its entry at the tick SSHON did. SSHOFF
 * (or a CKCHG) rings the doorbell again: the slave's next sync point ends its
 * run and it waits once more. SINIT (0x01000000) and MINIT (0x01800000) writes
 * are FRT input capture edges on the slave and the master.
 *
 * The 68EC000 sound CPU is the third slot of rl_saturn.cpu, empty until the
 * multi-ISA core can add it (rl_core_add_cpu, a third rl_sched_add_cpu);
 * SNDON and SNDOFF reach it through rl_saturn_config.sound.
 */
#include "saturn_int.h"

static uint32_t dma_read(void *opaque, uint32_t addr, uint32_t size)
{
    sat_cpu *sc = opaque;
    rl_saturn *m = sc->m;
    uint32_t p = sat_phys(addr);
    return p == UINT32_MAX ? 0 : sat_bus_read(m, p, size, m->sh[sc->id].dev.now);
}

static void dma_write(void *opaque, uint32_t addr, uint32_t size, uint32_t value)
{
    sat_cpu *sc = opaque;
    rl_saturn *m = sc->m;
    uint32_t p = sat_phys(addr);
    if (p != UINT32_MAX)
        sat_bus_write(m, p, size, value, m->sh[sc->id].dev.now);
}

static uint32_t irl_vector(void *opaque, uint32_t level)
{
    sat_cpu *sc = opaque;
    if (sc->id == RL_SATURN_MASTER)
        return sat_scu_vector(sc->m, level);
    return 64u + level / 2u;
}

static uint32_t slave_level(uint8_t bits) { return bits & 1u ? 6u : bits & 2u ? 2u : 0; }

void sat_slave_irl(rl_saturn *m, uint8_t bits, uint64_t now)
{
    m->slave_irl = bits;
    if (m->sched)
        rl_sh7604_irl(&m->sh[RL_SATURN_SLAVE], m->slave_on ? slave_level(bits) : 0, now);
}

static uint32_t cpu_ack(void *opaque, uint32_t level)
{
    sat_cpu *sc = opaque;
    rl_saturn *m = sc->m;
    rl_sh7604 *sh = &m->sh[sc->id];
    bool external = level < 16u && sh->irl && sh->irl >= level;
    uint32_t v = rl_sh7604_ack(sh, level);
    if (external && sc->id == RL_SATURN_SLAVE)
        sat_slave_irl(m, (uint8_t)(m->slave_irl & (sh->irl == 6u ? ~1u : ~2u)), sat_now(m, sc->id));
    return v;
}

static uint32_t cpu_read32(void *opaque, uint32_t addr)
{
    sat_cpu *sc = opaque;
    return rl_saturn_load(sc->m, addr, 4);
}

int rl_saturn_attach(rl_saturn *m, rl_sched *s, rl_sched_cpu *master, rl_sched_cpu *slave)
{
    if (m->sched || !s || !master || !slave || master == slave || rl_sched_of(master) != s || rl_sched_of(slave) != s)
        return -1;
    m->sched = s;
    m->cpu[RL_SATURN_MASTER] = master;
    m->cpu[RL_SATURN_SLAVE] = slave;
    m->cpu[RL_SATURN_SOUND] = NULL;
    for (unsigned i = 0; i < 2; i++) {
        rl_sh7604 *sh = &m->sh[i];
        *sh = (rl_sh7604){0};
        sh->ratio = 1;
        sh->slave = i == RL_SATURN_SLAVE;
        sh->bus = (rl_sh7604_bus){.opaque = &m->sc[i], .read = dma_read, .write = dma_write, .irl_vector = irl_vector};
        if (rl_sh7604_init(sh, s) != 0)
            goto fail;
    }
    if (sat_bus_attach(m) || sat_scu_attach(m) || sat_smpc_attach(m) || sat_vdp2_attach(m))
        goto fail;
    rl_sched_route(s, RL_SATURN_LINE_POWER, rl_sched_index(slave));
    return 0;
fail:
    m->sched = NULL;
    return -1;
}

static uint64_t slave_hook(rl_ctx *c, uint8_t *mem, uint64_t next)
{
    sat_cpu *sc = c->ints->opaque;
    rl_saturn *m = sc->m;
    if (m->slave_bell) {
        m->slave_bell = false;
        rl_sched_lower(m->sched, RL_SATURN_LINE_POWER);
        if (!m->slave_on || m->slave_restart) {
            rl_pending *p = &rl_common(c)->pend;
            p->kind = RL_PEND_EXIT_THREAD;
            p->pc = next;
            p->sp = RL_SP_NONE;
            p->code = 0;
            return RL_IRQ_REDIRECT;
        }
    }
    return rl_sh_irq_enter(c, mem, next);
}

int rl_saturn_bind(rl_saturn *m, unsigned cpu, struct rl_thread *t, uint8_t *mem)
{
    if (!m->sched || cpu > 1 || !t || m->sc[cpu].t)
        return -1;
    sat_cpu *sc = &m->sc[cpu];
    uint32_t line = cpu == RL_SATURN_MASTER ? RL_SATURN_LINE_MASTER : RL_SATURN_LINE_SLAVE;
    rl_sh7604_bind(&m->sh[cpu], t->ctx, &sc->ints, line);
    sc->ints.opaque = sc;
    sc->ints.ack = cpu_ack;
    sc->ints.read32 = cpu_read32;
    if (rl_sh_attach(m->cpu[cpu], t, &sc->ints) != 0)
        return -1;
    sc->t = t;
    m->mem = mem;
    if (cpu == RL_SATURN_SLAVE) {
        rl_sched_set_mask(m->cpu[cpu], 1ull << line | 1ull << RL_SATURN_LINE_POWER);
        rl_sched_set_irq(m->cpu[cpu], slave_hook);
    }
    return 0;
}

static void slave_body(rl_sched_cpu *k, void *arg)
{
    rl_saturn *m = arg;
    rl_ctx *c = m->sc[RL_SATURN_SLAVE].t->ctx;
    rl_sched_run(k);
    for (;;) {
        while (!m->slave_on || !m->slave_bell) {
            if (m->slave_on && m->slave_restart)
                break;
            if (!rl_sched_halt(k)) {
                rl_sched_leave(k);
                return;
            }
        }
        m->slave_bell = false;
        m->slave_restart = false;
        rl_sched_lower(m->sched, RL_SATURN_LINE_POWER);
        uint64_t now = rl_sched_now(k);
        if (m->slave_on_at > now)
            rl_sched_stall(k, m->slave_on_at - now);
        uint32_t pc = rl_saturn_slave_entry(m, c);
        if (!pc)
            continue;
        int r = rl_sh_run(c, m->mem, pc);
        rl_pending *p = &rl_common(c)->pend;
        if (r == RL_OK || p->kind != RL_PEND_EXIT_THREAD) {
            rl_sched_leave(k);
            return;
        }
        p->kind = RL_PEND_NONE;
    }
}

int rl_saturn_spawn_slave(rl_saturn *m)
{
    if (!m->sched || !m->sc[RL_SATURN_SLAVE].t || m->slave_spawned)
        return -1;
    if (rl_sched_spawn(m->cpu[RL_SATURN_SLAVE], slave_body, m) != 0)
        return -1;
    m->slave_spawned = true;
    m->ordered = true;
    return 0;
}

void sat_slave_power(rl_saturn *m, bool on, uint64_t now)
{
    if (on) {
        m->slave_restart = m->slave_on;
        m->slave_on_at = now;
        rl_sh7604_reset(&m->sh[RL_SATURN_SLAVE], true);
    }
    m->slave_on = on;
    m->slave_bell = true;
    if (m->sched)
        rl_sched_raise(m->sched, RL_SATURN_LINE_POWER);
}

void sat_frt_capture(rl_saturn *m, unsigned cpu, uint64_t now)
{
    if (!m->sched || cpu > 1)
        return;
    bool lv = m->fti[cpu];
    rl_sh7604_fti(&m->sh[cpu], !lv, now);
    rl_sh7604_fti(&m->sh[cpu], lv, now);
}

void sat_nmi(rl_saturn *m, uint64_t now)
{
    m->smpc.mshnmi = true;
    if (!m->sched)
        return;
    rl_sh7604_nmi(&m->sh[RL_SATURN_MASTER], false, now);
    rl_sh7604_nmi(&m->sh[RL_SATURN_MASTER], true, now);
}

void sat_clock_change(rl_saturn *m, bool to352, uint64_t now, bool nmi)
{
    uint64_t hz = rl_saturn_hz(m);
    m->smpc.rtc_base += (int64_t)((now - m->smpc.rtc_tick) / hz);
    m->smpc.rtc_tick = now;
    m->smpc.dotsel352 = to352;
    if (m->slave_on)
        sat_slave_power(m, false, now);
    if (m->smpc.sound_on) {
        m->smpc.sound_on = false;
        if (m->cfg.sound.power)
            m->cfg.sound.power(m->cfg.sound.opaque, false, now);
    }
    if (nmi)
        sat_nmi(m, now);
}

void rl_saturn_stop(rl_saturn *m)
{
    if (!m->sched)
        return;
    sat_vdp2_stop(m);
    rl_sched_cancel(m->sched, &m->smpc.ev.ev);
    rl_sched_cancel(m->sched, &m->scu.t1_ev.ev);
}

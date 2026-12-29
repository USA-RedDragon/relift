/**
 * @file keypad.c
 * @brief KEYINPUT and KEYCNT of both CPUs (KEYCNT reads back all 16 bits as
 * written, as the oracle's does; only bits 0 to 9, 14 and 15 act), the keypad
 * interrupt condition (any or all selected keys), EXTKEYIN of the ARM7 (X, Y,
 * pen down, hinge) and the host's input hook.
 *
 * Fresh C from GBATEK ("DS Keypad", "GBA Keypad Input"); the readback of
 * KEYCNT and EXTKEYIN's idle bits were read from the oracle.
 */
#include "nds_int.h"

#include <relift/pad.h>

enum { KEY_MASK = 0x3FF, CNT_IRQ = 0x4000, CNT_AND = 0x8000 };

static uint16_t released(const rl_nds *m) { return (uint16_t)(~m->pad.in.keys & KEY_MASK); }

static bool condition(const rl_nds *m, unsigned cpu)
{
    uint16_t cnt = m->pad.cnt[cpu], mask = cnt & KEY_MASK, down = m->pad.in.keys & KEY_MASK;
    if (!(cnt & CNT_IRQ))
        return false;
    if (cnt & CNT_AND)
        return (down & mask) == mask;
    return (down & mask) != 0;
}

static void evaluate(rl_nds *m, unsigned cpu, uint64_t tick)
{
    if (condition(m, cpu))
        nds_irq_set(m, cpu, RL_NDS_IRQ_KEYPAD, tick);
}

uint16_t nds_extkeyin(const rl_nds *m)
{
    const rl_nds_input *in = &m->pad.in;
    uint16_t v = 0x7F;
    if (in->x)
        v &= (uint16_t)~1u;
    if (in->y)
        v &= (uint16_t)~2u;
    if (in->touch || (m->dsi.on && m->dd.tsc.dsi))
        v &= (uint16_t)~0x40u;
    if (in->lid_closed)
        v |= 0x80;
    return v;
}

/* coverage: nds/registers arm9:0x04000130 arm7:0x04000130 arm7:0x04000136 */
uint32_t nds_keypad_read(rl_nds *m, unsigned cpu, uint32_t off)
{
    if (off == 0x130)
        return released(m) | (uint32_t)m->pad.cnt[cpu] << 16;
    return cpu == RL_NDS_ARM7 ? (uint32_t)m->rcnt | (uint32_t)nds_extkeyin(m) << 16 : 0;
}

/* coverage: nds/registers arm9:0x04000132 arm7:0x04000132 */
void nds_keypad_write(rl_nds *m, unsigned cpu, uint32_t v, uint32_t mask, uint64_t now)
{
    uint32_t mk = mask >> 16;
    m->pad.cnt[cpu] = (uint16_t)((m->pad.cnt[cpu] & ~mk) | ((v >> 16) & mk));
    evaluate(m, cpu, now);
}

/** @brief Publishes the keys the game reads as the pad hooks see it (select and start as minus and plus). */
static void publish(const rl_nds_input *in)
{
    static const uint32_t map[10] = {RL_PAD_A,  RL_PAD_B,    RL_PAD_MINUS, RL_PAD_PLUS, RL_PAD_RIGHT,
                                     RL_PAD_LEFT, RL_PAD_UP, RL_PAD_DOWN,  RL_PAD_R,    RL_PAD_L};
    rl_pad_state s = {.connected = true};
    for (unsigned i = 0; i < 10; i++)
        if (in->keys & (1u << i))
            s.buttons |= map[i];
    if (in->x)
        s.buttons |= RL_PAD_X;
    if (in->y)
        s.buttons |= RL_PAD_Y;
    rl_pad_publish(0, &s);
}

static void card_changed(rl_nds *m, uint64_t tick)
{
    if (m->dsi.ext9 & (1u << 8))
        nds_irq_set(m, RL_NDS_ARM9, 1u << 14, tick);
}

static void card_insert(rl_sched *s, rl_event *e, uint64_t tick)
{
    (void)s;
    rl_nds *m = e->opaque;
    m->dsi.mc &= (uint16_t)~1u;
    card_changed(m, tick);
}

/**
 * @brief GBATEK SCFG_MC and SCFG_CARD_INSERT_DELAY: eject is immediate; reinsertion is sensed after a programmable
 * delay. The ARM9 bit 14 attribution in DS Interrupts is tentative.
 * coverage: nds/dsi scfg.mc.insert cartridge.slot.insert irq.ie.cardchange9
 */
static void slot_input(rl_nds *m, bool ejected)
{
    uint64_t now = nds_now(m, RL_NDS_ARM9);
    if (m->sched)
        rl_sched_cancel(m->sched, &m->slot1_insert);
    if (ejected) {
        if (m->dsi.mc & 1u)
            return;
        m->dsi.mc = (uint16_t)((m->dsi.mc & ~12u) | 1u);
        nds_cart_assert_reset(m, now);
        if (m->sched)
            rl_sched_cancel(m->sched, &m->slot1_ireq);
        card_changed(m, now);
    } else if (m->dsi.mc & 1u) {
        m->slot1_insert = (rl_event){.fire = card_insert, .opaque = m};
        if (m->sched && m->dsi.insert_delay)
            rl_sched_post(m->sched, &m->slot1_insert, now + (uint64_t)m->dsi.insert_delay * 1024);
        else
            card_insert(m->sched, &m->slot1_insert, now);
    }
}

void rl_nds_set_input(rl_nds *m, const rl_nds_input *in)
{
    if (m->dsi.on && m->pad.in.slot1_ejected != in->slot1_ejected)
        slot_input(m, in->slot1_ejected);
    uint16_t before = m->pad.in.keys;
    rl_nds_input was = m->pad.in;
    m->pad.in = *in;
    m->pad.in.keys &= KEY_MASK;
    publish(&m->pad.in);
    if (was.touch != in->touch)
        nds_tsc_pen_edge(m);
    nds_i2c_buttons(m, &was, &m->pad.in, nds_now(m, RL_NDS_ARM7));
    if (m->pad.in.keys == before)
        return;
    for (unsigned cpu = 0; cpu < 2; cpu++)
        evaluate(m, cpu, nds_now(m, cpu));
}

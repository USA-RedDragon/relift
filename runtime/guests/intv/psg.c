/**
 * @file psg.c
 * @brief The AY-3-8914 register remap and volume layout over the shared
 * AY-3-8910 model (see psg.h for the sources).
 */
#include "psg.h"

#include <string.h>

const uint8_t intv_psg_reg8910[16] = {0, 2, 4, 11, 1, 3, 5, 12, 7, 6, 13, 8, 9, 10, 14, 15};

int intv_psg_init(intv_psg *p, uint32_t sys_hz, rl_ay_read_fn read_port, void *user)
{
    if (!p || !sys_hz)
        return -1;
    memset(p, 0, sizeof *p);
    rl_ay_config cfg = {RL_AY_AY3_8910, 2u, sys_hz, 2u};
    if (!rl_ay_init(&p->ay, &cfg, read_port, NULL, user))
        return -1;
    p->sys_hz = sys_hz;
    return 0;
}

void intv_psg_reset(intv_psg *p, uint64_t now)
{
    uint64_t ns = intv_psg_ns(p, now);
    for (uint8_t r = 0; r < 16u; r++) {
        rl_ay_select(&p->ay, ns, r);
        rl_ay_write(&p->ay, ns, 0u);
    }
    memset(p->vol, 0, sizeof p->vol);
}

uint64_t intv_psg_ns(const intv_psg *p, uint64_t cycles)
{
    uint64_t q = cycles / p->sys_hz, r = cycles % p->sys_hz;
    return q * 4000000000u + r * 4000000000u / p->sys_hz;
}

uint8_t intv_psg_read(intv_psg *p, unsigned n, uint64_t now)
{
    uint8_t reg = intv_psg_reg8910[n & 15u];
    uint64_t ns = intv_psg_ns(p, now);
    rl_ay_select(&p->ay, ns, reg);
    uint8_t v = rl_ay_read(&p->ay, ns);
    if (reg >= 8u && reg <= 10u)
        return (uint8_t)(p->vol[reg - 8u] & 0x3Fu);
    return v;
}

void intv_psg_write(intv_psg *p, unsigned n, uint8_t value, uint64_t now)
{
    uint8_t reg = intv_psg_reg8910[n & 15u];
    uint64_t ns = intv_psg_ns(p, now);
    uint8_t v = value;
    if (reg >= 8u && reg <= 10u) {
        p->vol[reg - 8u] = (uint8_t)(value & 0x3Fu);
        unsigned sel = (value >> 4) & 3u;
        if (sel == 1u || sel == 2u)
            p->soft_env++;
        v = (uint8_t)((value & 0x0Fu) | (sel ? 0x10u : 0u));
    }
    rl_ay_select(&p->ay, ns, reg);
    rl_ay_write(&p->ay, ns, v);
}

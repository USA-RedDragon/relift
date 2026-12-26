#include "agc_flip.h"

#define PRIMARY_LABEL_LO UINT32_C(0x800040a0)
#define PRIMARY_LABEL_HI UINT32_C(0xc)

bool rl_orbis_agc_flip_waits_on_label(const rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k)
{
    if (p->profile != &rl_orbis_pm4_gfx10 || k->opcode != 0x3c || k->count != 6 || !(k->body[0] & 0x10))
        return false;
    uint32_t slot = k->body[1] - PRIMARY_LABEL_LO;
    return k->body[2] == PRIMARY_LABEL_HI && slot < 16 * 8u && !(slot & 7);
}

bool rl_orbis_agc_flip_starts(const rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k)
{
    return p->profile == &rl_orbis_pm4_gfx10 && k->header == UINT32_C(0xc0027904) && k->body[0] == 0x342;
}

bool rl_orbis_agc_flip_decode(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, uint64_t end)
{
    uint32_t w[19];
    if (end - k->addr < RL_ORBIS_AGC_FLIP_DWORDS * 4u || !p->read(k->addr, w, sizeof w))
        return rl_orbis_pm4_fail(p, k, "truncated AGC flip reservation");
    uint32_t slot = w[2] - UINT32_C(0xc7010101);
    if ((slot & 7) || slot >= 16 * 8u || w[3])
        return rl_orbis_pm4_fail(p, k, "unsupported AGC flip index, port, or mode");
    if (w[4] != UINT32_C(0xc0043704) || w[5] != UINT32_C(0x06010000) || w[6] != 0xc343 || w[7])
        return rl_orbis_pm4_fail(p, k, "unsupported AGC flip argument packet");
    if (w[10] != UINT32_C(0xc0064900) || w[11] != UINT32_C(0x06200504) || w[12] != UINT32_C(0x42010000) ||
        w[15] != 1 || w[16] || (w[17] & UINT32_C(0xffffff00)) != UINT32_C(0x08000100))
        return rl_orbis_pm4_fail(p, k, "unsupported AGC flip release control");
    if (w[13] != PRIMARY_LABEL_LO + slot || w[14] != PRIMARY_LABEL_HI)
        return rl_orbis_pm4_fail(p, k, "inconsistent primary flip label");
    if (w[18] != UINT32_C(0xc02c1000))
        return rl_orbis_pm4_fail(p, k, "unsupported AGC flip reservation tail");
    uint64_t marker = (uint64_t)w[9] << 32 | w[8];
    if (!p->cb.flip)
        return rl_orbis_pm4_fail(p, k, "AGC flip without a VideoOut callback");
    uint32_t status = p->cb.flip(slot / 8, marker);
    if (status)
        return rl_orbis_pm4_fail(p, k, "VideoOut rejected AGC flip with %#x", status);
    return true;
}

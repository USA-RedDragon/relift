/**
 * @file fdc_pll.c
 * @brief The analog data separator of MAME's fdc_pll_t and the bit-level
 * encoders shared by the floppy controllers; see fdc_pll.h.
 */
#include "fdc_pll.h"

void rl_fdc_pll_set_clock(rl_fdc_pll *p, uint64_t period)
{
    p->period = (int64_t)period;
    p->period_adjust_base = p->period / 20;
    p->min_period = p->period * 3 / 4;
    p->max_period = p->period * 5 / 4;
}

void rl_fdc_pll_reset(rl_fdc_pll *p, uint64_t when)
{
    p->ctime = when;
    p->phase_adjust = 0;
    p->freq_hist = 0;
}

int rl_fdc_pll_get_next_bit(rl_fdc_pll *p, rl_fdc_edge_fn edge_fn, void *user, uint64_t *tm,
                            uint64_t limit)
{
    uint64_t edge = edge_fn(user, p->ctime);
    uint64_t next = (uint64_t)((int64_t)p->ctime + p->period + p->phase_adjust);
    if (next > limit)
        return -1;
    p->ctime = next;
    *tm = next;
    if (edge == RL_FDC_NEVER || edge > next) {
        p->phase_adjust = 0;
        return 0;
    }
    int64_t delta = (int64_t)edge - ((int64_t)next - p->period / 2);
    if (delta < 0)
        p->phase_adjust = -((-delta) * 65 / 100);
    else
        p->phase_adjust = delta * 65 / 100;
    if (delta < 0) {
        if (p->freq_hist < 0)
            p->freq_hist--;
        else
            p->freq_hist = -1;
    } else if (delta > 0) {
        if (p->freq_hist > 0)
            p->freq_hist++;
        else
            p->freq_hist = 1;
    } else
        p->freq_hist = 0;
    if (p->freq_hist) {
        int afh = p->freq_hist < 0 ? -p->freq_hist : p->freq_hist;
        if (afh > 1) {
            p->period += p->period_adjust_base * delta / p->period;
            if (p->period < p->min_period)
                p->period = p->min_period;
            else if (p->period > p->max_period)
                p->period = p->max_period;
        }
    }
    return 1;
}

bool rl_fdc_pll_write_next_bit(rl_fdc_pll *p, bool bit, rl_fdc_write_fn start,
                               rl_fdc_write_fn flux, void *user, uint64_t *tm, uint64_t limit)
{
    uint64_t etime = p->ctime + (uint64_t)p->period;
    if (etime > limit)
        return true;
    if (start)
        start(user, p->ctime);
    if (bit)
        flux(user, p->ctime + (uint64_t)(p->period / 2));
    *tm = etime;
    p->ctime = etime;
    return false;
}

uint16_t rl_fdc_crc_bit(uint16_t crc, int bit)
{
    if ((crc ^ (bit ? 0x8000 : 0x0000)) & 0x8000)
        return (uint16_t)((crc << 1) ^ 0x1021);
    return (uint16_t)(crc << 1);
}

uint16_t rl_fdc_mfm_cells(uint8_t byte, bool *context)
{
    bool last = *context;
    uint16_t raw = 0;
    for (int i = 0; i < 8; i++) {
        bool bit = (byte & (0x80 >> i)) != 0;
        if (!(bit || last))
            raw |= (uint16_t)(0x8000 >> (2 * i));
        if (bit)
            raw |= (uint16_t)(0x4000 >> (2 * i));
        last = bit;
    }
    *context = last;
    return raw;
}

uint16_t rl_fdc_fm_cells(uint8_t byte)
{
    uint16_t raw = 0xaaaa;
    for (int i = 0; i < 8; i++)
        if (byte & (0x80 >> i))
            raw |= (uint16_t)(0x4000 >> (2 * i));
    return raw;
}

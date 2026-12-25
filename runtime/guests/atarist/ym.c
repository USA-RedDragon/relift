/**
 * @file ym.c
 * @brief The ST's YM2149 with catch-up timing around emu2149.
 */
#include "ym.h"

#define YM_RATE (RL_YM_CLOCK_HZ / 8u)
#define YM_VOLUME_YM2149 1

static void core_reset(PSG *p)
{
    memset(p, 0, sizeof *p);
    PSG_setVolumeMode(p, YM_VOLUME_YM2149);
    PSG_setRate(p, YM_RATE);
    PSG_setClock(p, RL_YM_CLOCK_HZ);
    PSG_reset(p);
}

static void make_sample(rl_ym *y)
{
    rl_ym_sample out;
    PSG_calc(&y->psg);
    for (unsigned i = 0; i < 3; i++)
        out.ch[i] = (uint16_t)y->psg.ch_out[i];
    out.mix = (uint16_t)(out.ch[0] + out.ch[1] + out.ch[2]);
    y->samples++;
    if (y->count == RL_YM_BUF) {
        y->head = (y->head + 1) % RL_YM_BUF;
        y->count--;
        y->dropped++;
    }
    y->buf[(y->head + y->count) % RL_YM_BUF] = out;
    y->count++;
}

static uint8_t pin_level(const rl_ym *y, unsigned port)
{
    return (y->mixer & (0x40u << port)) ? y->port[port] : 0xFFu;
}

/// coverage: atarist/hardware ym.ports
static void update_pins(rl_ym *y, uint64_t ns)
{
    for (unsigned p = 0; p < 2; p++) {
        uint8_t v = pin_level(y, p);
        if (v != y->pins[p]) {
            y->pins[p] = v;
            if (y->port_fn)
                y->port_fn(y->user, ns, p, v);
        }
    }
}

void rl_ym_reset(rl_ym *y)
{
    rl_ym_port_fn fn = y->port_fn;
    void *user = y->user;
    core_reset(&y->psg);
    y->mixer = 0;
    y->port[0] = y->port[1] = 0;
    y->reg = 0;
    y->pins[0] = y->pins[1] = 0xFF;
    y->samples = 0;
    y->head = 0;
    y->count = 0;
    y->dropped = 0;
    y->port_fn = fn;
    y->user = user;
}

void rl_ym_set_port_hook(rl_ym *y, rl_ym_port_fn fn, void *user)
{
    y->port_fn = fn;
    y->user = user;
}

void rl_ym_catch_up(rl_ym *y, uint64_t ns)
{
    while ((y->samples + 1) * RL_YM_SAMPLE_NS <= ns)
        make_sample(y);
}

void rl_ym_select(rl_ym *y, uint64_t ns, uint8_t value)
{
    rl_ym_catch_up(y, ns);
    y->reg = value & 15u;
}

/// coverage: atarist/hardware ym.regs
void rl_ym_write(rl_ym *y, uint64_t ns, uint8_t value)
{
    rl_ym_catch_up(y, ns);
    if (y->reg == 7)
        y->mixer = value;
    if (y->reg >= 14) {
        y->port[y->reg - 14u] = value;
        update_pins(y, ns);
        return;
    }
    PSG_writeReg(&y->psg, y->reg, value);
    if (y->reg == 7)
        update_pins(y, ns);
}

uint8_t rl_ym_read(rl_ym *y, uint64_t ns)
{
    rl_ym_catch_up(y, ns);
    if (y->reg == 7)
        return y->mixer;
    if (y->reg >= 14)
        return pin_level(y, y->reg - 14u);
    return PSG_readReg(&y->psg, y->reg);
}

uint8_t rl_ym_pins(const rl_ym *y, unsigned port)
{
    return pin_level(y, port & 1u);
}

uint64_t rl_ym_next_sample(const rl_ym *y)
{
    return (y->samples + 1) * RL_YM_SAMPLE_NS;
}

size_t rl_ym_drain(rl_ym *y, rl_ym_sample *out, size_t max)
{
    size_t n = y->count < max ? y->count : max;
    for (size_t i = 0; i < n; i++)
        out[i] = y->buf[(y->head + i) % RL_YM_BUF];
    y->head = (y->head + n) % RL_YM_BUF;
    y->count -= n;
    return n;
}

void rl_ym_save(const rl_ym *y, rl_stw *w)
{
    const PSG *p = &y->psg;
    stw_bytes(w, p->reg, sizeof p->reg);
    stw_u32(w, (uint32_t)p->out);
    stw_u32(w, p->clk);
    stw_u32(w, p->rate);
    stw_u32(w, p->base_incr);
    stw_u8(w, p->quality);
    stw_u8(w, p->clk_div);
    for (unsigned i = 0; i < 3; i++) {
        stw_u16(w, p->count[i]);
        stw_u8(w, p->volume[i]);
        stw_u16(w, p->freq[i]);
        stw_u8(w, p->edge[i]);
        stw_u8(w, p->tmask[i]);
        stw_u8(w, p->nmask[i]);
        stw_u16(w, (uint16_t)p->ch_out[i]);
    }
    stw_u32(w, p->mask);
    stw_u32(w, p->base_count);
    stw_u8(w, p->env_ptr);
    stw_u8(w, p->env_face);
    stw_u8(w, p->env_continue);
    stw_u8(w, p->env_attack);
    stw_u8(w, p->env_alternate);
    stw_u8(w, p->env_hold);
    stw_u8(w, p->env_pause);
    stw_u16(w, p->env_freq);
    stw_u32(w, p->env_count);
    stw_u32(w, p->noise_seed);
    stw_u8(w, p->noise_scaler);
    stw_u8(w, p->noise_count);
    stw_u8(w, p->noise_freq);
    stw_u32(w, p->realstep);
    stw_u32(w, p->psgtime);
    stw_u32(w, p->psgstep);
    stw_u32(w, p->freq_limit);
    stw_u8(w, p->adr);
    stw_u8(w, y->mixer);
    stw_u8(w, y->port[0]);
    stw_u8(w, y->port[1]);
    stw_u8(w, y->reg);
    stw_u8(w, y->pins[0]);
    stw_u8(w, y->pins[1]);
    stw_u64(w, y->samples);
}

bool rl_ym_load(rl_ym *y, rl_str *r)
{
    PSG *p = &y->psg;
    core_reset(p);
    str_bytes(r, p->reg, sizeof p->reg);
    p->out = (int32_t)str_u32(r);
    p->clk = str_u32(r);
    p->rate = str_u32(r);
    p->base_incr = str_u32(r);
    p->quality = str_u8(r);
    p->clk_div = str_u8(r);
    for (unsigned i = 0; i < 3; i++) {
        p->count[i] = str_u16(r);
        p->volume[i] = str_u8(r);
        p->freq[i] = str_u16(r);
        p->edge[i] = str_u8(r);
        p->tmask[i] = str_u8(r);
        p->nmask[i] = str_u8(r);
        p->ch_out[i] = (int16_t)str_u16(r);
    }
    p->mask = str_u32(r);
    p->base_count = str_u32(r);
    p->env_ptr = str_u8(r);
    p->env_face = str_u8(r);
    p->env_continue = str_u8(r);
    p->env_attack = str_u8(r);
    p->env_alternate = str_u8(r);
    p->env_hold = str_u8(r);
    p->env_pause = str_u8(r);
    p->env_freq = str_u16(r);
    p->env_count = str_u32(r);
    p->noise_seed = str_u32(r);
    p->noise_scaler = str_u8(r);
    p->noise_count = str_u8(r);
    p->noise_freq = str_u8(r);
    p->realstep = str_u32(r);
    p->psgtime = str_u32(r);
    p->psgstep = str_u32(r);
    p->freq_limit = str_u32(r);
    p->adr = str_u8(r);
    y->mixer = str_u8(r);
    y->port[0] = str_u8(r);
    y->port[1] = str_u8(r);
    y->reg = str_u8(r);
    y->pins[0] = str_u8(r);
    y->pins[1] = str_u8(r);
    y->samples = str_u64(r);
    y->head = 0;
    y->count = 0;
    return !r->bad;
}

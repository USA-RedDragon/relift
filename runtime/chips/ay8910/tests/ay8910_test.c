/**
 * @file ay8910_test.c
 * @brief The shared AY-3-8910, AY-3-8912, AY-3-8913 and YM2149: a scripted
 * register sequence (tones, noise, every envelope shape, the mixer, volumes,
 * bursts of writes inside one sample and writes exactly on, and one
 * nanosecond either side of, a sample boundary) played through rl_ay and
 * through a bare emu2149 stepped by hand must give identical sample streams
 * at the five clocks of the MSX, Vectrex, Atari ST, ZX Spectrum 128 and
 * Amstrad CPC, for both volume tables and with the YM2149 clock divider; the
 * register read masks, the ports, the bus, exact sample times over ten
 * minutes of chip time, the buffer, and the save state.
 */
#include "runner.h"
#include "ay8910.h"

#include <stdlib.h>
#include <string.h>

typedef struct clock_case {
    const char *name;
    uint32_t num;
    uint32_t den;
} clock_case;

static const clock_case CLOCKS[5] = {
    {"msx", 3579545u, 2u},
    {"vectrex", 1500000u, 1u},
    {"atarist", 2000000u, 1u},
    {"zx128", 1773450u, 1u},
    {"cpc", 1000000u, 1u},
};

typedef struct ev {
    uint64_t ns;
    uint32_t order;
    uint8_t reg;
    uint8_t val;
    uint8_t kind;
} ev;

#define EV_REG 0
#define EV_DIV_ON 1
#define EV_DIV_OFF 2

typedef struct script {
    ev *e;
    size_t n;
    size_t cap;
} script;

static uint32_t rng_state;

static uint32_t rnd(void)
{
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 17;
    rng_state ^= rng_state << 5;
    return rng_state;
}

static void push(script *s, uint64_t ns, uint8_t kind, uint8_t reg, uint8_t val)
{
    if (s->n == s->cap) {
        s->cap = s->cap ? s->cap * 2 : 4096;
        s->e = realloc(s->e, s->cap * sizeof *s->e);
    }
    s->e[s->n] = (ev){ns, (uint32_t)s->n, reg, val, kind};
    s->n++;
}

static int ev_cmp(const void *a, const void *b)
{
    const ev *x = a;
    const ev *y = b;
    if (x->ns != y->ns)
        return x->ns < y->ns ? -1 : 1;
    return x->order < y->order ? -1 : x->order > y->order;
}

static uint64_t ref_time(const clock_case *c, uint64_t k)
{
    return (uint64_t)((unsigned __int128)k * 8000000000ull * c->den / c->num);
}

static void put_tone(script *s, uint64_t ns, unsigned ch, unsigned period)
{
    push(s, ns, EV_REG, (uint8_t)(ch * 2), (uint8_t)period);
    push(s, ns + 1, EV_REG, (uint8_t)(ch * 2 + 1), (uint8_t)(period >> 8));
}

static void build_script(script *s, const clock_case *c, bool with_divider)
{
    uint64_t t = 1000;
    rng_state = 0x9E3779B9u;
    s->n = 0;
    push(s, 0, EV_REG, 7, 0x38);
    for (unsigned ch = 0; ch < 3; ch++)
        push(s, 10, EV_REG, (uint8_t)(8 + ch), 0x0F);
    while (t < 250000000ull) {
        unsigned ch = rnd() % 3;
        put_tone(s, t, ch, 1 + rnd() % 0x400);
        push(s, t + 5000, EV_REG, (uint8_t)(8 + ch), (uint8_t)(rnd() % 16));
        if (rnd() % 8 == 0)
            push(s, t + 9000, EV_REG, 7, (uint8_t)(0x38 ^ (rnd() & 7)));
        t += 150000 + rnd() % 400000;
    }
    push(s, t, EV_REG, 7, 0x00);
    while (t < 450000000ull) {
        push(s, t, EV_REG, 6, (uint8_t)(rnd() % 32));
        push(s, t + 3000, EV_REG, (uint8_t)(8 + rnd() % 3), (uint8_t)(8 + rnd() % 8));
        if (rnd() % 4 == 0)
            push(s, t + 6000, EV_REG, 7, (uint8_t)(rnd() & 0x3F));
        t += 200000 + rnd() % 600000;
    }
    push(s, t, EV_REG, 7, 0x00);
    for (unsigned ch = 0; ch < 3; ch++)
        push(s, t + 10, EV_REG, (uint8_t)(8 + ch), 0x10);
    for (unsigned shape = 0; shape < 16; shape++) {
        uint64_t base = 450000000ull + shape * 37000000ull;
        unsigned period = 1 + rnd() % 0x180;
        push(s, base, EV_REG, 11, (uint8_t)period);
        push(s, base + 7, EV_REG, 12, (uint8_t)(period >> 8));
        put_tone(s, base + 20, shape % 3, 40 + rnd() % 300);
        push(s, base + 50, EV_REG, 7, (uint8_t)(shape & 1 ? 0x38 : 0x30 ^ (shape & 7)));
        push(s, base + 90, EV_REG, 13, (uint8_t)shape);
        if (shape % 5 == 4)
            push(s, base + 20000000ull, EV_REG, 13, (uint8_t)shape);
    }
    t = 1060000000ull;
    for (unsigned burst = 0; burst < 400; burst++) {
        unsigned ch = rnd() % 3;
        push(s, t, EV_REG, (uint8_t)(ch * 2), (uint8_t)rnd());
        push(s, t, EV_REG, (uint8_t)(ch * 2 + 1), (uint8_t)(rnd() & 15));
        push(s, t + 1, EV_REG, (uint8_t)(8 + ch), (uint8_t)(rnd() % 32));
        push(s, t + 2, EV_REG, 7, (uint8_t)(rnd() & 0x3F));
        push(s, t + 2, EV_REG, 13, (uint8_t)(rnd() & 15));
        push(s, t + 3, EV_REG, 6, (uint8_t)(rnd() & 31));
        t += 300 + rnd() % 30000;
    }
    {
        for (unsigned i = 0; i < 600; i++) {
            uint64_t k = 1 + rnd() % 3000000u;
            uint64_t at = ref_time(c, k);
            int64_t d = (int64_t)(rnd() % 3) - 1;
            if (at < 1000000000ull + (uint64_t)(rnd() % 100000000u))
                at = 1000000000ull + (rnd() % 100000000u);
            at = (uint64_t)((int64_t)at + d);
            push(s, at, EV_REG, (uint8_t)(rnd() % 14), (uint8_t)rnd());
            if (rnd() % 3 == 0)
                push(s, at, EV_REG, (uint8_t)(8 + rnd() % 3), (uint8_t)(rnd() % 32));
        }
    }
    if (with_divider) {
        push(s, 300000000ull, EV_DIV_ON, 0, 0);
        push(s, 700000000ull, EV_DIV_OFF, 0, 0);
        push(s, 1100000000ull, EV_DIV_ON, 0, 0);
        push(s, 1150000001ull, EV_DIV_OFF, 0, 0);
    }
    qsort(s->e, s->n, sizeof *s->e, ev_cmp);
}

static void oracle_init(PSG *p, const clock_case *c, bool ym)
{
    uint32_t clk = c->num;
    uint32_t rate = clk / 8;
    memset(p, 0, sizeof *p);
    PSG_setVolumeMode(p, ym ? 1 : 2);
    if (c->den != 1 || clk % 8 != 0) {
        rate = clk;
        clk = clk * 8;
    }
    PSG_setRate(p, rate);
    PSG_setClock(p, clk);
    PSG_reset(p);
}

typedef struct stream {
    rl_ay_sample *s;
    size_t n;
    size_t cap;
} stream;

static void stream_push(stream *st, const rl_ay_sample *x)
{
    if (st->n == st->cap) {
        st->cap = st->cap ? st->cap * 2 : 65536;
        st->s = realloc(st->s, st->cap * sizeof *st->s);
    }
    st->s[st->n++] = *x;
}

static void oracle_to(PSG *p, const clock_case *c, uint64_t *k, uint64_t ns, stream *out)
{
    while (ref_time(c, *k + 1) <= ns) {
        rl_ay_sample x;
        PSG_calc(p);
        for (unsigned i = 0; i < 3; i++)
            x.ch[i] = (uint16_t)p->ch_out[i];
        x.mix = (uint16_t)(x.ch[0] + x.ch[1] + x.ch[2]);
        stream_push(out, &x);
        (*k)++;
    }
}

static void drain_all(rl_ay *a, stream *out)
{
    rl_ay_sample tmp[256];
    size_t n;
    while ((n = rl_ay_drain(a, tmp, 256)) != 0)
        for (size_t i = 0; i < n; i++)
            stream_push(out, &tmp[i]);
}

static void advance(rl_ay *a, uint64_t from, uint64_t to, stream *out)
{
    for (uint64_t t = from + 1000000; t < to; t += 1000000) {
        rl_ay_catch_up(a, t);
        drain_all(a, out);
    }
}

static bool run_case(const clock_case *c, bool ym, bool with_divider, size_t *samples_out, size_t *nonzero_out)
{
    script sc = {0};
    stream got = {0};
    stream want = {0};
    PSG o;
    rl_ay a;
    uint64_t k = 0;
    bool same = true;
    rl_ay_config cfg = {ym ? RL_AY_YM2149 : RL_AY_AY3_8910, 2, c->num, c->den};
    build_script(&sc, c, with_divider);
    oracle_init(&o, c, ym);
    same = rl_ay_init(&a, &cfg, NULL, NULL, NULL);
    for (size_t i = 0; same && i < sc.n; i++) {
        const ev *e = &sc.e[i];
        advance(&a, i ? sc.e[i - 1].ns : 0, e->ns, &got);
        oracle_to(&o, c, &k, e->ns, &want);
        if (e->kind == EV_REG) {
            rl_ay_select(&a, e->ns, e->reg);
            rl_ay_write(&a, e->ns, e->val);
            PSG_writeReg(&o, e->reg, e->val);
        } else {
            rl_ay_set_divider(&a, e->ns, e->kind == EV_DIV_ON);
            PSG_setClockDivider(&o, e->kind == EV_DIV_ON);
        }
        drain_all(&a, &got);
    }
    if (same) {
        advance(&a, sc.e[sc.n - 1].ns, 1400000000ull, &got);
        oracle_to(&o, c, &k, 1400000000ull, &want);
        rl_ay_catch_up(&a, 1400000000ull);
        drain_all(&a, &got);
        same = got.n == want.n && got.n > (uint64_t)c->num / (8ull * c->den) &&
               memcmp(got.s, want.s, got.n * sizeof *got.s) == 0 && a.dropped == 0;
    }
    *samples_out = got.n;
    *nonzero_out = 0;
    for (size_t i = 0; i < got.n; i++)
        if (got.s[i].mix)
            (*nonzero_out)++;
    free(sc.e);
    free(got.s);
    free(want.s);
    return same;
}

static void stream_test(unsigned idx, bool ym, bool div)
{
    size_t n = 0;
    size_t nz = 0;
    CHECK(run_case(&CLOCKS[idx], ym, div, &n, &nz));
    CHECK(n > (uint64_t)CLOCKS[idx].num / (8ull * CLOCKS[idx].den));
    CHECK(nz > n / 4);
}

TEST(ay_stream_msx_matches_emu2149)
{
    stream_test(0, false, false);
    stream_test(0, true, false);
}

TEST(ay_stream_vectrex_matches_emu2149)
{
    stream_test(1, false, false);
    stream_test(1, true, false);
}

TEST(ay_stream_atarist_matches_emu2149)
{
    stream_test(2, true, false);
    stream_test(2, false, false);
}

TEST(ay_stream_zx128_matches_emu2149)
{
    stream_test(3, false, false);
    stream_test(3, true, false);
}

TEST(ay_stream_cpc_matches_emu2149)
{
    stream_test(4, false, false);
    stream_test(4, true, false);
}

TEST(ay_ym2149_clock_divider_matches_emu2149)
{
    for (unsigned i = 0; i < 5; i++)
        stream_test(i, true, true);
}

TEST(ay_ym_and_ay_volume_tables_differ)
{
    rl_ay a;
    rl_ay y;
    rl_ay_config ca = {RL_AY_AY3_8910, 2, 1000000u, 1u};
    rl_ay_config cy = {RL_AY_YM2149, 2, 1000000u, 1u};
    rl_ay_sample sa[64];
    rl_ay_sample sy[64];
    rl_ay *both[2] = {&a, &y};
    CHECK(rl_ay_init(&a, &ca, NULL, NULL, NULL));
    CHECK(rl_ay_init(&y, &cy, NULL, NULL, NULL));
    for (unsigned i = 0; i < 2; i++) {
        rl_ay_select(both[i], 0, 7);
        rl_ay_write(both[i], 0, 0x3F);
        rl_ay_select(both[i], 0, 8);
        rl_ay_write(both[i], 0, 1);
        rl_ay_catch_up(both[i], 100000);
    }
    CHECK_EQ(rl_ay_drain(&a, sa, 64), 12);
    CHECK_EQ(rl_ay_drain(&y, sy, 64), 12);
    CHECK_EQ(sa[11].ch[0], 0x30);
    CHECK_EQ(sy[11].ch[0], 0x10);
    CHECK_EQ(sa[11].mix, 0x30);
    for (unsigned i = 0; i < 2; i++) {
        rl_ay_select(both[i], 100000, 8);
        rl_ay_write(both[i], 100000, 15);
        rl_ay_catch_up(both[i], 120000);
    }
    CHECK_EQ(rl_ay_drain(&a, sa, 64), 3);
    CHECK_EQ(rl_ay_drain(&y, sy, 64), 3);
    CHECK_EQ(sa[2].ch[0], 0xFF0);
    CHECK_EQ(sy[2].ch[0], 0xFF0);
    for (unsigned i = 0; i < 2; i++) {
        rl_ay_select(both[i], 120000, 8);
        rl_ay_write(both[i], 120000, 0x0E);
        rl_ay_catch_up(both[i], 140000);
    }
    CHECK_EQ(rl_ay_drain(&a, sa, 64), 2);
    CHECK_EQ(rl_ay_drain(&y, sy, 64), 2);
    CHECK_EQ(sa[1].ch[0], 0xD00);
    CHECK_EQ(sy[1].ch[0], 0xB40);
}

TEST(ay_write_is_heard_only_after_the_samples_completed_before_it)
{
    rl_ay a;
    rl_ay_config c = {RL_AY_AY3_8910, 2, 1000000u, 1u};
    rl_ay_sample s[8];
    CHECK(rl_ay_init(&a, &c, NULL, NULL, NULL));
    rl_ay_select(&a, 0, 7);
    rl_ay_write(&a, 0, 0x3F);
    rl_ay_select(&a, 0, 8);
    rl_ay_write(&a, 8000, 15);
    rl_ay_catch_up(&a, 9000);
    CHECK_EQ(rl_ay_drain(&a, s, 8), 1);
    CHECK_EQ(s[0].mix, 0);
    rl_ay_select(&a, 17000, 8);
    rl_ay_write(&a, 17000, 0);
    rl_ay_catch_up(&a, 25000);
    CHECK_EQ(rl_ay_drain(&a, s, 8), 2);
    CHECK_EQ(s[0].mix, 0xFF0);
    CHECK_EQ(s[1].mix, 0);
    rl_ay_select(&a, 32000, 8);
    rl_ay_write(&a, 32000, 15);
    rl_ay_catch_up(&a, 41000);
    CHECK_EQ(rl_ay_drain(&a, s, 8), 2);
    CHECK_EQ(s[0].mix, 0);
    CHECK_EQ(s[1].mix, 0xFF0);
}

static uint8_t reg_after(rl_ay_variant v, unsigned reg, uint8_t val)
{
    rl_ay a;
    rl_ay_config c = {v, 2, 1000000u, 1u};
    rl_ay_init(&a, &c, NULL, NULL, NULL);
    rl_ay_select(&a, 0, (uint8_t)reg);
    rl_ay_write(&a, 0, val);
    return rl_ay_read(&a, 0);
}

TEST(ay_read_masks_follow_the_data_sheet_and_the_ym2149_reads_every_bit)
{
    static const uint8_t ay_mask[16] = {0xFF, 0x0F, 0xFF, 0x0F, 0xFF, 0x0F, 0x1F, 0xFF, 0x1F, 0x1F, 0x1F, 0xFF, 0xFF, 0x0F, 0xFF, 0xFF};
    for (unsigned r = 0; r < 14; r++) {
        for (unsigned v = 0; v < 256; v += 5) {
            CHECK_EQ(reg_after(RL_AY_AY3_8910, r, (uint8_t)v), v & ay_mask[r]);
            CHECK_EQ(reg_after(RL_AY_AY3_8912, r, (uint8_t)v), v & ay_mask[r]);
            CHECK_EQ(reg_after(RL_AY_AY3_8913, r, (uint8_t)v), v & ay_mask[r]);
            CHECK_EQ(reg_after(RL_AY_YM2149, r, (uint8_t)v), v);
        }
    }
    CHECK_EQ(reg_after(RL_AY_AY3_8910, 7, 0xC5), 0xC5);
    CHECK_EQ(reg_after(RL_AY_AY3_8910, 1, 0xFF), 0x0F);
    CHECK_EQ(reg_after(RL_AY_AY3_8910, 6, 0xFF), 0x1F);
    CHECK_EQ(reg_after(RL_AY_AY3_8910, 8, 0xFF), 0x1F);
    CHECK_EQ(reg_after(RL_AY_AY3_8910, 13, 0xFF), 0x0F);
}

TEST(ay_reads_leave_the_audio_untouched_and_a_selected_register_is_masked_to_4_bits)
{
    rl_ay a;
    rl_ay_config c = {RL_AY_AY3_8910, 2, 1000000u, 1u};
    CHECK(rl_ay_init(&a, &c, NULL, NULL, NULL));
    rl_ay_select(&a, 0, 0xF3);
    rl_ay_write(&a, 0, 0x5A);
    CHECK_EQ(a.s.reg, 3);
    CHECK_EQ(rl_ay_read(&a, 0), 0x0A);
    rl_ay_select(&a, 0, 0x13);
    CHECK_EQ(a.s.reg, 3);
}

typedef struct port_log {
    unsigned reads[2];
    uint8_t in[2];
    unsigned writes;
    struct {
        uint64_t ns;
        unsigned port;
        uint8_t pins;
    } w[16];
} port_log;

static uint8_t log_read(void *user, unsigned port)
{
    port_log *l = user;
    l->reads[port]++;
    return l->in[port];
}

static void log_write(void *user, uint64_t ns, unsigned port, uint8_t pins)
{
    port_log *l = user;
    if (l->writes < 16) {
        l->w[l->writes].ns = ns;
        l->w[l->writes].port = port;
        l->w[l->writes].pins = pins;
    }
    l->writes++;
}

static void wr(rl_ay *a, uint64_t ns, unsigned reg, uint8_t v)
{
    rl_ay_select(a, ns, (uint8_t)reg);
    rl_ay_write(a, ns, v);
}

static uint8_t rd(rl_ay *a, uint64_t ns, unsigned reg)
{
    rl_ay_select(a, ns, (uint8_t)reg);
    return rl_ay_read(a, ns);
}

TEST(ay_ports_read_the_callback_as_inputs_and_the_latch_as_outputs)
{
    rl_ay a;
    port_log l = {{0, 0}, {0xA5, 0x3C}, 0, {{0, 0, 0}}};
    rl_ay_config c = {RL_AY_AY3_8910, 2, 1000000u, 1u};
    CHECK(rl_ay_init(&a, &c, log_read, log_write, &l));
    CHECK_EQ(rd(&a, 10, 14), 0xA5);
    CHECK_EQ(rd(&a, 10, 15), 0x3C);
    CHECK_EQ(l.reads[0], 1);
    CHECK_EQ(l.reads[1], 1);
    wr(&a, 20, 14, 0x11);
    wr(&a, 20, 15, 0x22);
    CHECK_EQ(rd(&a, 30, 14), 0xA5);
    CHECK_EQ(rd(&a, 30, 15), 0x3C);
    CHECK_EQ(rl_ay_pins(&a, 0), 0xFF);
    wr(&a, 40, 7, 0x40);
    CHECK_EQ(rd(&a, 50, 14), 0x11);
    CHECK_EQ(rd(&a, 50, 15), 0x3C);
    CHECK_EQ(rl_ay_pins(&a, 0), 0x11);
    CHECK_EQ(rl_ay_pins(&a, 1), 0xFF);
    wr(&a, 60, 7, 0xC0);
    CHECK_EQ(rd(&a, 70, 15), 0x22);
    CHECK_EQ(rl_ay_pins(&a, 1), 0x22);
    wr(&a, 80, 14, 0x77);
    CHECK_EQ(rd(&a, 90, 14), 0x77);
    CHECK_EQ(l.reads[0], 2);
    CHECK_EQ(l.reads[1], 3);
    wr(&a, 100, 7, 0x00);
    CHECK_EQ(rd(&a, 110, 14), 0xA5);
    CHECK_EQ(rd(&a, 110, 15), 0x3C);
}

TEST(ay_port_write_callback_reports_writes_and_direction_changes)
{
    rl_ay a;
    port_log l;
    rl_ay_config c = {RL_AY_AY3_8910, 2, 1000000u, 1u};
    memset(&l, 0, sizeof l);
    CHECK(rl_ay_init(&a, &c, log_read, log_write, &l));
    wr(&a, 100, 14, 0x12);
    CHECK_EQ(l.writes, 1);
    CHECK_EQ(l.w[0].ns, 100);
    CHECK_EQ(l.w[0].port, 0);
    CHECK_EQ(l.w[0].pins, 0xFF);
    wr(&a, 200, 7, 0x40);
    CHECK_EQ(l.writes, 2);
    CHECK_EQ(l.w[1].ns, 200);
    CHECK_EQ(l.w[1].port, 0);
    CHECK_EQ(l.w[1].pins, 0x12);
    wr(&a, 300, 15, 0x34);
    CHECK_EQ(l.writes, 3);
    CHECK_EQ(l.w[2].port, 1);
    CHECK_EQ(l.w[2].pins, 0xFF);
    wr(&a, 400, 14, 0x56);
    CHECK_EQ(l.writes, 4);
    CHECK_EQ(l.w[3].pins, 0x56);
    wr(&a, 500, 7, 0x40);
    CHECK_EQ(l.writes, 4);
    wr(&a, 600, 7, 0xC0);
    CHECK_EQ(l.writes, 5);
    CHECK_EQ(l.w[4].port, 1);
    CHECK_EQ(l.w[4].pins, 0x34);
    wr(&a, 700, 3, 0x0F);
    CHECK_EQ(l.writes, 5);
}

TEST(ay_ports_without_callbacks_read_ff_and_missing_ports_have_no_pins)
{
    rl_ay a;
    port_log l;
    rl_ay_config c8912 = {RL_AY_AY3_8912, rl_ay_default_ports(RL_AY_AY3_8912), 1000000u, 1u};
    rl_ay_config c8913 = {RL_AY_AY3_8913, rl_ay_default_ports(RL_AY_AY3_8913), 1000000u, 1u};
    memset(&l, 0, sizeof l);
    l.in[0] = 0x12;
    l.in[1] = 0x34;
    CHECK_EQ(rl_ay_default_ports(RL_AY_AY3_8910), 2);
    CHECK_EQ(rl_ay_default_ports(RL_AY_YM2149), 2);
    CHECK_EQ(c8912.ports, 1);
    CHECK_EQ(c8913.ports, 0);
    CHECK(rl_ay_init(&a, &c8912, NULL, NULL, NULL));
    CHECK_EQ(rd(&a, 0, 14), 0xFF);
    CHECK_EQ(rd(&a, 0, 15), 0xFF);
    CHECK(rl_ay_init(&a, &c8912, log_read, log_write, &l));
    CHECK_EQ(rd(&a, 0, 14), 0x12);
    CHECK_EQ(rd(&a, 0, 15), 0xFF);
    CHECK_EQ(l.reads[1], 0);
    wr(&a, 10, 7, 0xC0);
    CHECK_EQ(l.writes, 1);
    CHECK_EQ(l.w[0].port, 0);
    CHECK_EQ(l.w[0].pins, 0);
    wr(&a, 10, 15, 0x99);
    CHECK_EQ(rd(&a, 20, 15), 0x99);
    CHECK_EQ(l.writes, 1);
    wr(&a, 30, 14, 0x55);
    CHECK_EQ(l.writes, 2);
    CHECK(rl_ay_init(&a, &c8913, log_read, log_write, &l));
    l.writes = 0;
    l.reads[0] = 0;
    CHECK_EQ(rd(&a, 0, 14), 0xFF);
    wr(&a, 5, 14, 0x01);
    wr(&a, 6, 7, 0x40);
    CHECK_EQ(l.writes, 0);
    CHECK_EQ(l.reads[0], 0);
}

TEST(ay_reset_keeps_the_configuration_and_the_callbacks)
{
    rl_ay a;
    port_log l;
    rl_ay_config c = {RL_AY_YM2149, 2, 2000000u, 1u};
    memset(&l, 0, sizeof l);
    l.in[0] = 0x66;
    CHECK(rl_ay_init(&a, &c, log_read, log_write, &l));
    wr(&a, 100000, 0, 0x55);
    wr(&a, 100000, 14, 0x01);
    rl_ay_reset(&a);
    CHECK_EQ(a.s.samples, 0);
    CHECK_EQ(a.count, 0);
    CHECK_EQ(a.dropped, 0);
    CHECK_EQ(rl_ay_next_sample(&a), 4000);
    CHECK_EQ(rd(&a, 0, 0), 0);
    CHECK_EQ(rd(&a, 0, 14), 0x66);
    CHECK_EQ(a.s.cfg.variant, RL_AY_YM2149);
}

TEST(ay_init_refuses_nonsense_parameters_and_leaves_the_chip_alone)
{
    rl_ay a;
    rl_ay_config good = {RL_AY_AY3_8910, 2, 1000000u, 1u};
    rl_ay_config zero = good;
    rl_ay_config den0 = good;
    rl_ay_config den_big = good;
    rl_ay_config ports3 = good;
    rl_ay_config variant = good;
    zero.clock_num = 0;
    den0.clock_den = 0;
    den_big.clock_den = 1001;
    ports3.ports = 3;
    variant.variant = (rl_ay_variant)9;
    CHECK(rl_ay_init(&a, &good, NULL, NULL, NULL));
    wr(&a, 0, 0, 0x42);
    CHECK(!rl_ay_init(&a, &zero, NULL, NULL, NULL));
    CHECK(!rl_ay_init(&a, &den0, NULL, NULL, NULL));
    CHECK(!rl_ay_init(&a, &den_big, NULL, NULL, NULL));
    CHECK(!rl_ay_init(&a, &ports3, NULL, NULL, NULL));
    CHECK(!rl_ay_init(&a, &variant, NULL, NULL, NULL));
    CHECK_EQ(rd(&a, 0, 0), 0x42);
}

typedef struct bus_env {
    rl_ay a;
} bus_env;

TEST(ay_bus_modes_follow_bdir_and_bc1)
{
    bus_env e;
    rl_ay_config c = {RL_AY_AY3_8910, 2, 1000000u, 1u};
    CHECK(rl_ay_init(&e.a, &c, NULL, NULL, NULL));
    CHECK_EQ(rl_ay_bus(&e.a, 10, true, true, 0x03), 0x03);
    CHECK_EQ(e.a.s.reg, 3);
    CHECK_EQ(rl_ay_bus(&e.a, 20, true, false, 0xAB), 0xAB);
    CHECK_EQ(e.a.s.regs[3], 0xAB);
    CHECK_EQ(rl_ay_bus(&e.a, 30, false, true, 0xEE), 0x0B);
    CHECK_EQ(rl_ay_bus(&e.a, 40, false, false, 0x77), 0x77);
    CHECK_EQ(e.a.s.regs[3], 0xAB);
    CHECK_EQ(e.a.s.reg, 3);
    CHECK_EQ(rl_ay_bus(&e.a, 50, true, true, 0xFA), 0xFA);
    CHECK_EQ(e.a.s.reg, 10);
    CHECK_EQ(rl_ay_bus(&e.a, 60, true, false, 0x1F), 0x1F);
    CHECK_EQ(rl_ay_bus(&e.a, 70, false, true, 0), 0x1F);
    CHECK_EQ(rl_ay_bus(&e.a, 10000, false, false, 0x42), 0x42);
    CHECK_EQ(e.a.s.samples, 1);
}

TEST(ay_bus_catches_up_before_acting)
{
    rl_ay a;
    rl_ay_config c = {RL_AY_AY3_8910, 2, 1000000u, 1u};
    rl_ay_sample s[4];
    CHECK(rl_ay_init(&a, &c, NULL, NULL, NULL));
    rl_ay_bus(&a, 0, true, true, 7);
    rl_ay_bus(&a, 0, true, false, 0x3F);
    rl_ay_bus(&a, 0, true, true, 8);
    rl_ay_bus(&a, 9000, true, false, 15);
    CHECK_EQ(a.s.samples, 1);
    rl_ay_bus(&a, 17000, false, false, 0);
    CHECK(rl_ay_drain(&a, s, 4) == 2);
    CHECK_EQ(s[0].mix, 0);
    CHECK_EQ(s[1].mix, 0xFF0);
}

TEST(ay_bus_drives_ports_like_the_cpc_and_vectrex_wiring)
{
    rl_ay a;
    port_log l;
    rl_ay_config c = {RL_AY_AY3_8912, 1, 1000000u, 1u};
    memset(&l, 0, sizeof l);
    l.in[0] = 0xC3;
    CHECK(rl_ay_init(&a, &c, log_read, log_write, &l));
    rl_ay_bus(&a, 0, true, true, 7);
    rl_ay_bus(&a, 0, true, false, 0x3F);
    rl_ay_bus(&a, 0, true, true, 14);
    CHECK_EQ(rl_ay_bus(&a, 0, false, true, 0), 0xC3);
    rl_ay_bus(&a, 0, true, false, 0x01);
    CHECK_EQ(l.writes, 1);
    CHECK_EQ(l.w[0].pins, 0xFF);
    rl_ay_bus(&a, 0, true, true, 7);
    rl_ay_bus(&a, 0, true, false, 0x7F);
    CHECK_EQ(l.writes, 2);
    CHECK_EQ(l.w[1].pins, 0x01);
}

static bool exact_clock_check(const clock_case *c, uint64_t seconds)
{
    rl_ay a;
    rl_ay_config cfg = {RL_AY_AY3_8912, 1, c->num, c->den};
    uint64_t end = seconds * 1000000000ull;
    uint64_t checked = 0;
    if (!rl_ay_init(&a, &cfg, NULL, NULL, NULL))
        return false;
    for (uint64_t t = 0; t < end;) {
        t += 3000000007ull;
        if (t > end)
            t = end;
        rl_ay_catch_up(&a, t);
        a.count = 0;
        unsigned __int128 lim = (unsigned __int128)(t + 1) * c->num;
        unsigned __int128 per = (unsigned __int128)8000000000ull * c->den;
        uint64_t want_made = (uint64_t)((lim + per - 1) / per) - 1;
        if (a.s.samples != want_made)
            return false;
        if (rl_ay_next_sample(&a) != ref_time(c, want_made + 1))
            return false;
        if (rl_ay_sample_time(&cfg, want_made + 1) != ref_time(c, want_made + 1))
            return false;
        if (a.s.samples > 0 && ref_time(c, a.s.samples) > t)
            return false;
        checked++;
    }
    return checked > 100;
}

static bool sample_time_function_exact(const clock_case *c)
{
    rl_ay_config cfg = {RL_AY_AY3_8910, 2, c->num, c->den};
    uint64_t k = 1;
    for (unsigned i = 0; i < 2000000; i++) {
        if (rl_ay_sample_time(&cfg, k) != ref_time(c, k))
            return false;
        k += 1 + (rnd() % 700);
    }
    for (k = 1; k < 50000; k++)
        if (rl_ay_sample_time(&cfg, k) != ref_time(c, k))
            return false;
    return rl_ay_sample_time(&cfg, 0) == 0;
}

TEST(ay_sample_times_do_not_drift_over_ten_minutes_at_the_msx_clock)
{
    rng_state = 77;
    CHECK(exact_clock_check(&CLOCKS[0], 600));
    CHECK(sample_time_function_exact(&CLOCKS[0]));
}

TEST(ay_sample_times_do_not_drift_over_ten_minutes_at_the_vectrex_clock)
{
    rng_state = 78;
    CHECK(exact_clock_check(&CLOCKS[1], 600));
    CHECK(sample_time_function_exact(&CLOCKS[1]));
}

TEST(ay_sample_times_do_not_drift_over_ten_minutes_at_the_atari_st_clock)
{
    rng_state = 79;
    CHECK(exact_clock_check(&CLOCKS[2], 600));
    CHECK(sample_time_function_exact(&CLOCKS[2]));
}

TEST(ay_sample_times_do_not_drift_over_ten_minutes_at_the_spectrum_clock)
{
    rng_state = 80;
    CHECK(exact_clock_check(&CLOCKS[3], 600));
    CHECK(sample_time_function_exact(&CLOCKS[3]));
}

TEST(ay_sample_times_do_not_drift_over_ten_minutes_at_the_cpc_clock)
{
    rng_state = 81;
    CHECK(exact_clock_check(&CLOCKS[4], 600));
    CHECK(sample_time_function_exact(&CLOCKS[4]));
}

TEST(ay_sample_times_are_exact_for_awkward_rationals)
{
    static const clock_case odd[] = {
        {"odd1", 1773447u, 1u}, {"odd2", 3546895u, 2u}, {"odd3", 999983u, 7u}, {"odd4", 4294967295u, 1000u}, {"odd5", 1u, 1u}, {"odd6", 7u, 3u},
    };
    rng_state = 99;
    for (unsigned i = 0; i < sizeof odd / sizeof odd[0]; i++) {
        CHECK(sample_time_function_exact(&odd[i]));
        rl_ay a;
        rl_ay_config cfg = {RL_AY_AY3_8913, 0, odd[i].num, odd[i].den};
        CHECK(rl_ay_init(&a, &cfg, NULL, NULL, NULL));
        uint64_t last = 0;
        for (unsigned j = 0; j < 20000; j++) {
            uint64_t want = ref_time(&odd[i], a.s.samples + 1);
            CHECK_EQ(rl_ay_next_sample(&a), want);
            CHECK(want >= last);
            last = want;
            rl_ay_catch_up(&a, want);
            a.count = 0;
        }
    }
}

TEST(ay_buffer_drops_the_oldest_and_counts_them)
{
    rl_ay a;
    rl_ay_config c = {RL_AY_AY3_8910, 2, 1000000u, 1u};
    rl_ay_sample out[RL_AY_BUF + 8];
    stream want = {0};
    PSG o;
    uint64_t k = 0;
    clock_case cc = {"cpc", 1000000u, 1u};
    unsigned total = RL_AY_BUF + 1234;
    CHECK(rl_ay_init(&a, &c, NULL, NULL, NULL));
    oracle_init(&o, &cc, false);
    wr(&a, 0, 7, 0x3E);
    PSG_writeReg(&o, 7, 0x3E);
    wr(&a, 0, 8, 0x0F);
    PSG_writeReg(&o, 8, 0x0F);
    wr(&a, 0, 0, 0x07);
    PSG_writeReg(&o, 0, 0x07);
    rl_ay_catch_up(&a, (uint64_t)total * 8000);
    oracle_to(&o, &cc, &k, (uint64_t)total * 8000, &want);
    CHECK_EQ(want.n, total);
    CHECK_EQ(a.dropped, 1234);
    CHECK_EQ(a.count, RL_AY_BUF);
    CHECK_EQ(rl_ay_drain(&a, out, RL_AY_BUF + 8), RL_AY_BUF);
    CHECK(memcmp(out, want.s + 1234, RL_AY_BUF * sizeof *out) == 0);
    CHECK_EQ(a.count, 0);
    CHECK_EQ(a.dropped, 1234);
    CHECK_EQ(rl_ay_drain(&a, out, 8), 0);
    free(want.s);
}

TEST(ay_drain_returns_at_most_max_oldest_first)
{
    rl_ay a;
    rl_ay_config c = {RL_AY_AY3_8910, 2, 1000000u, 1u};
    rl_ay_sample s[10];
    rl_ay_sample rest[10];
    CHECK(rl_ay_init(&a, &c, NULL, NULL, NULL));
    wr(&a, 0, 7, 0x3E);
    wr(&a, 0, 8, 0x0F);
    wr(&a, 0, 0, 0x03);
    rl_ay_catch_up(&a, 8 * 8000);
    CHECK_EQ(a.count, 8);
    CHECK_EQ(rl_ay_drain(&a, s, 3), 3);
    CHECK_EQ(a.count, 5);
    CHECK_EQ(rl_ay_drain(&a, rest, 10), 5);
    CHECK_EQ(a.count, 0);
}

static bool states_equal(const rl_ay_state *x, const rl_ay_state *y)
{
    return memcmp(x->psg.reg, y->psg.reg, sizeof x->psg.reg) == 0 && memcmp(x->regs, y->regs, sizeof x->regs) == 0 && x->reg == y->reg &&
           x->pins[0] == y->pins[0] && x->pins[1] == y->pins[1] && x->divided == y->divided && x->samples == y->samples &&
           x->next_ns == y->next_ns && x->frac == y->frac && x->psg.env_ptr == y->psg.env_ptr && x->psg.noise_seed == y->psg.noise_seed &&
           x->psg.base_count == y->psg.base_count && x->psg.out == y->psg.out && x->psg.clk_div == y->psg.clk_div &&
           memcmp(x->psg.count, y->psg.count, sizeof x->psg.count) == 0 && memcmp(x->psg.edge, y->psg.edge, sizeof x->psg.edge) == 0;
}

TEST(ay_save_state_has_no_pointers_and_restore_replays_the_same_stream)
{
    rl_ay a;
    rl_ay b;
    rl_ay_state saved;
    rl_ay_state copy;
    rl_ay_state after_a;
    rl_ay_state after_b;
    stream sa = {0};
    stream sb = {0};
    port_log l;
    rl_ay_config c = {RL_AY_YM2149, 2, 1773450u, 1u};
    memset(&l, 0, sizeof l);
    CHECK(rl_ay_init(&a, &c, log_read, log_write, &l));
    wr(&a, 0, 7, 0x36);
    wr(&a, 0, 0, 0x50);
    wr(&a, 0, 8, 0x1F);
    wr(&a, 0, 9, 0x0C);
    wr(&a, 0, 2, 0x21);
    wr(&a, 0, 11, 0x40);
    wr(&a, 0, 13, 0x0A);
    wr(&a, 0, 6, 0x07);
    wr(&a, 0, 15, 0x5A);
    rl_ay_set_divider(&a, 100, true);
    rl_ay_catch_up(&a, 12345678);
    rl_ay_save(&a, &saved);
    CHECK(saved.psg.voltbl == NULL);
    memcpy(&copy, &saved, sizeof copy);
    CHECK(rl_ay_init(&b, &c, log_read, log_write, &l));
    rl_ay_restore(&b, &copy);
    CHECK_EQ(b.count, 0);
    a.count = 0;
    a.head = 0;
    for (uint64_t t = 12345678; t < 90000000; t += 5000011) {
        wr(&a, t, 0, (uint8_t)(t >> 3));
        wr(&b, t, 0, (uint8_t)(t >> 3));
        drain_all(&a, &sa);
        drain_all(&b, &sb);
    }
    rl_ay_catch_up(&a, 90000000);
    rl_ay_catch_up(&b, 90000000);
    drain_all(&a, &sa);
    drain_all(&b, &sb);
    CHECK(sa.n > 10000);
    CHECK_EQ(sa.n, sb.n);
    CHECK(memcmp(sa.s, sb.s, sa.n * sizeof *sa.s) == 0);
    rl_ay_save(&a, &after_a);
    rl_ay_save(&b, &after_b);
    CHECK(states_equal(&after_a, &after_b));
    CHECK_EQ(rd(&b, 90000000, 15), 0);
    CHECK_EQ(rl_ay_pins(&b, 1), 0xFF);
    free(sa.s);
    free(sb.s);
}

TEST(ay_save_after_save_is_stable_and_a_restored_chip_saves_the_same_state)
{
    rl_ay a;
    rl_ay b;
    rl_ay_state s1;
    rl_ay_state s2;
    rl_ay_config c = {RL_AY_AY3_8910, 2, 3579545u, 2u};
    CHECK(rl_ay_init(&a, &c, NULL, NULL, NULL));
    wr(&a, 0, 7, 0x38);
    wr(&a, 0, 8, 0x0F);
    wr(&a, 0, 0, 0x10);
    rl_ay_catch_up(&a, 777777);
    rl_ay_save(&a, &s1);
    CHECK(rl_ay_init(&b, &c, NULL, NULL, NULL));
    rl_ay_restore(&b, &s1);
    rl_ay_save(&b, &s2);
    CHECK(states_equal(&s1, &s2));
    CHECK_EQ(rl_ay_next_sample(&b), rl_ay_next_sample(&a));
}

TEST(ay_divider_is_ignored_on_the_ay_and_halves_the_ym2149_core_rate)
{
    rl_ay a;
    rl_ay y;
    rl_ay_config ca = {RL_AY_AY3_8910, 2, 1000000u, 1u};
    rl_ay_config cy = {RL_AY_YM2149, 2, 1000000u, 1u};
    CHECK(rl_ay_init(&a, &ca, NULL, NULL, NULL));
    CHECK(rl_ay_init(&y, &cy, NULL, NULL, NULL));
    rl_ay_set_divider(&a, 0, true);
    rl_ay_set_divider(&y, 0, true);
    CHECK(!a.s.divided);
    CHECK(y.s.divided);
    CHECK_EQ(a.s.psg.clk_div, 0);
    CHECK_EQ(y.s.psg.clk_div, 1);
    rl_ay_set_divider(&y, 0, false);
    CHECK(!y.s.divided);
    CHECK_EQ(y.s.psg.clk_div, 0);
}

TEST(ay_time_going_backwards_makes_no_samples)
{
    rl_ay a;
    rl_ay_config c = {RL_AY_AY3_8910, 2, 1000000u, 1u};
    CHECK(rl_ay_init(&a, &c, NULL, NULL, NULL));
    rl_ay_catch_up(&a, 100000);
    CHECK_EQ(a.s.samples, 12);
    rl_ay_catch_up(&a, 50000);
    CHECK_EQ(a.s.samples, 12);
    CHECK_EQ(rd(&a, 10, 0), 0);
    CHECK_EQ(a.s.samples, 12);
}

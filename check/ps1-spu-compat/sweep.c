/* Differential test: link with a second copy of the voice module with its
 * two API symbols renamed. Everything crossing the mixer boundary is paired. */
#include "ps1_int.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void gate_step(rl_ps1 *);
void gate_key(ps1_spu *, uint32_t, uint16_t);
static rl_ps1 pair[2];
static struct observation {
    int16_t l, r;
    unsigned outputs, touches, irq, cd, wet;
    int32_t sends[2];
    uint32_t addresses[128];
} obs[2];
static unsigned side, cases, frames, audible, at, scenario;
static const char *group;
static bool inject;
static uint32_t random_word = 0x6d7b59f3;
static unsigned draw(void)
{
    random_word = random_word * 1664525u + 1013904223u;
    return random_word >> 16;
}
void ps1_spu_output(ps1_spu *s, int16_t l, int16_t r)
{
    (void)s;
    obs[side].l = l;
    obs[side].r = r;
    obs[side].outputs++;
}
void ps1_spu_touch(rl_ps1 *m, uint32_t addr)
{
    (void)m;
    if (obs[side].touches >= 128) abort();
    obs[side].addresses[obs[side].touches++] = addr;
}
void ps1_spu_irq(rl_ps1 *m) { (void)m; obs[side].irq++; }
bool ps1_cdaudio_pop(rl_ps1 *m, int32_t *l, int32_t *r)
{
    (void)m;
    obs[side].cd++;
    *l = (int16_t)(frames * 599u);
    *r = (int16_t)(frames * 2017u);
    return true;
}
void ps1_spu_reverb_step(rl_ps1 *m, int32_t l, int32_t r, int32_t *a, int32_t *b)
{
    (void)m;
    obs[side].wet++;
    obs[side].sends[0] = l;
    obs[side].sends[1] = r;
    *a = m->spu.regs[0x184/2] ? (int16_t)(frames * 313u) : 0;
    *b = m->spu.regs[0x186/2] ? (int16_t)(frames * 71u) : 0;
}
static void compare(const char *what, const void *a, const void *b, size_t n)
{
    if (memcmp(a, b, n) == 0) return;
    const uint8_t *x = a, *y = b;
    size_t i = 0;
    while (x[i] == y[i]) ++i;
    fprintf(stderr, "%s scenario=%u frame=%u %s byte=%zu gate=%02x candidate=%02x PCM=(%d,%d)/(%d,%d)\n",
            group, scenario, at, what, i, x[i], y[i], obs[0].l, obs[0].r, obs[1].l, obs[1].r);
    exit(1);
}
static void advance(unsigned n)
{
    ps1_spu *a = &pair[0].spu, *b = &pair[1].spu;
    while (n--) {
        memset(obs, 0, sizeof obs);
        side = 0;
        gate_step(pair);
        side = 1;
        ps1_spu_voices_step(pair + 1);
        if (inject && frames == 11) obs[1].l ^= 1;
        compare("outputs", obs, obs+1, sizeof obs[0]);
        if (obs[0].outputs != 1) abort();
        compare("regs", a->regs, b->regs, sizeof a->regs);
        compare("voices", a->voice, b->voice, sizeof a->voice);
        compare("control", &a->endx, &b->endx, offsetof(ps1_spu,out)-offsetof(ps1_spu,endx));
        compare("capture", &a->capture_pos, &b->capture_pos, sizeof a->capture_pos);
        for (unsigned j = 0; j < 4096; j += 1024)
            compare("RAM", a->ram + j + (at*2 % 1024), b->ram + j + (at*2 % 1024), 2);
        audible += obs[0].l != 0 || obs[0].r != 0;
        ++frames;
        ++at;
        ++a->steps;
        ++b->steps;
    }
    compare("all SPU", a, b, sizeof *a);
}
static void key(unsigned off, unsigned bits)
{
    pair[0].spu.regs[off/2] = pair[1].spu.regs[off/2] = bits;
    gate_key(&pair[0].spu, off, bits);
    ps1_spu_key(&pair[1].spu, off, bits);
}
static void begin(const char *label, unsigned index, unsigned header, unsigned flags, unsigned pitch)
{
    group = label;
    scenario = index;
    ++cases;
    at = 0;
    ps1_spu *s = &pair[0].spu;
    memset(s, 0, sizeof *s);
    s->regs[0x1aa/2] = 0xc000;
    s->regs[0x180/2] = 0x3fff;
    s->regs[0x182/2] = 0x3291;
    for (unsigned j = 0; j < 24; ++j) {
        uint16_t *r = s->regs + 8*j;
        r[0] = 0x39b2;
        r[1] = 0x4417;
        r[2] = pitch;
        r[3] = 0x400 + 8*j;
        r[4] = 0x000f;
        r[5] = 0x1fdf;
        for (unsigned k = 0; k < 4; ++k) {
            uint8_t *p = s->ram + r[3]*8 + k*16;
            p[0] = header;
            p[1] = k == 0 ? flags : k == 3 ? 3 : 0;
            for (unsigned z = 2; z < 16; ++z) p[z] = draw();
        }
    }
    pair[1].spu = *s;
    key(0x188, 1);
}
static void reg(unsigned off, unsigned value)
{
    for (int i = 0; i < 2; ++i) pair[i].spu.regs[off/2] = value;
}
static void envelopes(void)
{
    /* Prime the divider close to its carry as well as at zero, so even the
     * slowest rates have an opportunity to step. */
    const unsigned rates[] = {128,16,128,32}, modes[] = {2,1,4,2};
    for (unsigned phase = 0; phase < 4; ++phase)
        for (unsigned mode = 0; mode < modes[phase]; ++mode)
            for (unsigned rate = 0; rate < rates[phase]; ++rate) {
                begin("adsr", phase*1024+mode*128+rate, 0x23, 7, 0x10ef);
                advance(10);
                reg(8, phase == 0 ? (mode<<15 | rate<<8) : phase == 1 ? rate<<4 : 0);
                reg(10, phase == 2 ? (mode<<14 | rate<<6) : phase == 3 ? (mode<<5 | rate) : 0);
                const int levels[] = {0,1,0x3fff,0x5fff,0x6000,0x6001,0x7ffe,0x7fff,-1,-32768};
                for (unsigned j = 0; j < sizeof levels / sizeof *levels; ++j) {
                    reg(12, levels[j]);
                    for (unsigned i = 0; i < 2; ++i) {
                        ps1_voice *v = pair[i].spu.voice;
                        v->phase = phase;
                        v->env = levels[j];
                        v->adsr.counter = 0x7fff;
                    }
                    advance(16);
                }
            }
}
int main(int argc, char **argv)
{
    (void)argv;
    inject = argc > 1;
    for (unsigned h = 0; h < 256; ++h)
        for (unsigned f = 0; f < 8; ++f) {
            begin("block", h*8+f, h, f, 0x100f);
            advance(9);
            if (f & 2) {
                reg(14, 0x403);
                for (int i = 0; i < 2; ++i) {
                    pair[i].spu.voice[0].loop = 0x2018;
                    pair[i].spu.voice[0].loop_written = true;
                }
            }
            advance(151);
        }
    envelopes();
    for (unsigned c = 0; c < 64; ++c) {
        begin("noise", c, 0x14, 7, 4096);
        reg(0x1aa, 0xc000 | c<<8);
        reg(0x194, 1);
        advance(65540);
    }
    for (unsigned v = 0; v < 1024; ++v) {
        begin("sweep", v, 0x22, 7, 0x1ab5);
        advance(9);
        reg(0, 0x8000 | (v>>7)<<12 | (v&127));
        reg(0x182, 0x8000 | (v>>7)<<12 | (v&127));
        for (int i = 0; i < 2; ++i) {
            pair[i].spu.voice[0].vol_env[0].counter = 0x7fff;
            pair[i].spu.main_env[1].counter = 0x7fff;
            pair[i].spu.main_vol[1] = -16381;
        }
        advance(72);
    }
    for (unsigned n = 0; n < 256; ++n) {
        begin("pitch", n, n, 7, n*257);
        key(0x188, 0xffff);
        key(0x18a, 0xffff);
        reg(0x190, 0xffff);
        reg(0x192, 0xff);
        reg(0x194, n & 1);
        for (unsigned i = 0; i < 24; ++i) reg(16*i+4, draw());
        advance(64);
        key(0x18c, draw());
        key(0x18e, draw());
        key(0x188, draw());
        advance(96);
    }
    for (unsigned n = 0; n < 100; ++n) {
        unsigned header = draw();
        unsigned flags = draw();
        begin("mixed", n, header, flags, draw());
        for (unsigned k = 0; k < 160; ++k) {
            for (unsigned i = 0; i < 8; ++i) {
                unsigned off = 2*(draw()%0xde);
                reg(off, draw());
            }
            reg(0x1aa, draw() | (k%9 ? 0xc000 : 0));
            unsigned port = 0x188 + 2*(draw()%4);
            key(port, draw());
            advance(13);
        }
    }
    /* Warm restarts at arbitrary fractional positions and divider residues.
     * Unlike the sequential cases these don't depend on reaching a rare state
     * naturally; in particular exercise negative direct gains entering sweeps. */
    for (unsigned n = 0; n < 512; ++n) {
        begin("resume", n, n & 255, 7, 4096);
        key(0x188, 0xffff);
        key(0x18a, 0xff);
        advance(16);
        ps1_spu *s = &pair[0].spu;
        for (unsigned i = 0; i < 24; ++i) {
            ps1_voice *v = &s->voice[i];
            for (unsigned j = 0; j < 6; ++j) s->regs[8*i+j] = draw();
            v->env = (int16_t)draw();
            v->phase = draw()%5;
            v->counter = draw() & 4095;
            v->adsr.counter = draw() & 32767;
            for (unsigned j = 0; j < 2; ++j) {
                v->vol[j] = (int16_t)draw();
                v->vol_env[j].counter = draw() & 32767;
            }
        }
        for (unsigned i = 0x180/2; i < 0x1bc/2; ++i) s->regs[i] = draw();
        s->noise_level = draw();
        s->noise_cnt = draw() & 7;
        s->noise_div = draw() & 32767;
        pair[1].spu = *s;
        advance(128);
    }
    printf("%u scenarios, %u matched stereo pairs (%u nonzero)\n", cases, frames, audible);
    return 0;
}

/* Use the real IRQ latch, not the callback counter in sweep.c. */
#include "ps1_int.h"
#include <stdio.h>
#include <string.h>

void gate_step(rl_ps1 *);
void gate_key(ps1_spu *, uint32_t, uint16_t);
static rl_ps1 pair[2];
static ps1_spu *const a = &pair[0].spu, *const b = &pair[1].spu;

enum { FRAMES = 48, IRQ_LATCH = 0x40, NEVER = -1 };

static void init(unsigned n)
{
    memset(pair, 0, sizeof pair);
    for (unsigned i = 0; i < 2; ++i) {
        ps1_spu *s = &pair[i].spu;
        /* Keep other decoders, reverb and capture away from the tested IRQs. */
        for (unsigned v = 0; v < 24; ++v)
            s->voice[v].addr = 0x5000;
        s->rev_addr = 0x20000;
        s->capture_pos = 128;
        s->regs[0x1aa/2] = 0xc000;
        s->regs[8*n+2] = 0x1000;
        s->regs[8*n+3] = 0xfffe;
        (i ? ps1_spu_key : gate_key)(s, n < 16 ? 0x188 : 0x18a, 1u << (n % 16));
    }
}

static void enable_irq(unsigned irq)
{
    a->regs[0x1a4/2] = b->regs[0x1a4/2] = irq;
    a->regs[0x1aa/2] = b->regs[0x1aa/2] = 0xc040;
}

static int step(const char *test, unsigned n, int frame)
{
    gate_step(pair);
    ps1_spu_voices_step(pair + 1);
    if (!memcmp(a, b, sizeof *a)) return 0;
    fprintf(stderr, "%s voice=%u irq=%04x frame=%d addr gate=%05x candidate=%05x STATX gate=%04x candidate=%04x\n",
            test, n, a->regs[0x1a4/2], frame, a->voice[n].addr, b->voice[n].addr,
            a->statx, b->statx);
    return 1;
}

static int wrap(unsigned n, unsigned irq, int enable, int expected)
{
    init(n);
    int first = NEVER;
    for (int frame = 0; frame < FRAMES; ++frame) {
        if (frame == 20 && (a->voice[n].addr != 0 || a->voice[n].avail != 13)) {
            fprintf(stderr, "missed wrap precondition for voice %u\n", n);
            return 1;
        }
        if (frame == enable) enable_irq(irq);
        if (step("wrap timing", n, frame)) return 1;
        if (first == NEVER && (a->statx & IRQ_LATCH)) first = frame;
    }
    /* The complete state comparison checks the candidate latch on every frame. */
    if (enable == 20 && first != expected) {
        fprintf(stderr, "wrap timing voice=%u irq=%04x first=%d expected=%d (-1 means never)\n",
                n, irq, first, expected);
        return 1;
    }
    return 0;
}

static int timing(void)
{
    const struct { unsigned irq; int first; } cases[] = {
        {0xfffe, 20}, {0xffff, NEVER}, {0, 23}, {1, 35},
    };
    for (unsigned n = 0; n < 24; ++n)
        for (unsigned i = 0; i < sizeof cases / sizeof *cases; ++i)
            if (wrap(n, cases[i].irq, 20, cases[i].first) ||
                wrap(n, cases[i].irq, 1, NEVER)) return 1;
    puts("wrap timing: 24 voices x 4 IRQ addresses x 2 enable times x 48 frames matched; exact first hits at enable frame 20");
    return 0;
}

static int repeat(void)
{
    const unsigned last = RL_PS1_SPU_RAM - 16;
    init(0);
    /* Mark the last block as loop start; end+repeat on the block at zero. */
    a->ram[last + 1] = b->ram[last + 1] = 4;
    a->ram[1] = b->ram[1] = 3;
    a->ram[last + 14] = b->ram[last + 14] = 0x76;
    a->ram[2] = b->ram[2] = 0x32;
    unsigned wraps = 0, zero_headers = 0, jumps = 0;
    for (int frame = 0; frame < 3 * FRAMES; ++frame) {
        unsigned prev = a->voice[0].addr;
        if (step("wrap repeat", 0, frame)) return 1;
        const ps1_voice *v = &a->voice[0];
        if (prev == RL_PS1_SPU_RAM - 2 && v->addr == 0) ++wraps;
        if (prev == 0 && v->addr == 4 && v->flags == 3) ++zero_headers;
        if (prev == 16 && v->addr == last + 4 && (a->endx & 1) &&
            v->loop == last && v->phase < 3) ++jumps;
    }
    if (wraps < 2 || zero_headers < 2 || jumps < 2) {
        fprintf(stderr, "wrap repeat: need two traversals: wraps=%u zero headers=%u loop jumps=%u\n",
                wraps, zero_headers, jumps);
        return 1;
    }
    puts("wrap repeat: traversals through zero and back to the final block matched");
    return 0;
}

static int mid_block(bool fetch)
{
    const char *test = fetch ? "wrap mid-fetch" : "wrap mid-idle";
    /* Fetch compares addr; idle compares the previous halfword. Both should
     * hit IRQ word FFFF exactly (0x7fff8), not just an aligned block match. */
    const unsigned addr = fetch ? 0x7fff8 : 0x7fffa;
    init(0);
    for (int frame = 0; frame < FRAMES; ++frame) {
        const ps1_voice *v = &a->voice[0];
        bool at_probe = v->addr == addr && (v->avail <= 10) == fetch;
        if (at_probe) {
            if (a->statx & IRQ_LATCH) {
                fprintf(stderr, "%s: IRQ already latched before enabling\n", test);
                return 1;
            }
            enable_irq(0xffff);
        }
        if (step(test, 0, frame)) return 1;
        if (at_probe) {
            if (!(a->statx & IRQ_LATCH) || v->addr != addr + (fetch ? 2 : 0)) {
                fprintf(stderr, "%s: missed first hit or decoder transition at frame=%d addr=%05x STATX=%04x\n",
                        test, frame, v->addr, a->statx);
                return 1;
            }
            printf("%s: exact FFFF IRQ matched on enable frame %d\n", test, frame);
            return 0;
        }
    }
    fprintf(stderr, "%s: never reached the mid-block enable point\n", test);
    return 1;
}

int main(int argc, char **argv)
{
    if (argc == 1) return timing() || repeat() || mid_block(true) || mid_block(false);
    if (argc == 2) {
        if (!strcmp(argv[1], "timing")) return timing();
        if (!strcmp(argv[1], "repeat")) return repeat();
        if (!strcmp(argv[1], "mid-fetch")) return mid_block(true);
        if (!strcmp(argv[1], "mid-idle")) return mid_block(false);
    }
    fprintf(stderr, "usage: %s [timing|repeat|mid-fetch|mid-idle]\n", argv[0]);
    return 2;
}

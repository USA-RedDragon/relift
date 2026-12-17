/* Use the real IRQ latch, not the callback counter in sweep.c. */
#include "ps1_int.h"
#include <stdio.h>
#include <string.h>

void gate_step(rl_ps1 *);
void gate_key(ps1_spu *, uint32_t, uint16_t);
static rl_ps1 pair[2];

static int wrap(unsigned n, unsigned irq, unsigned enable)
{
    memset(pair, 0, sizeof pair);
    for (unsigned i = 0; i < 2; ++i) {
        ps1_spu *s = &pair[i].spu;
        s->regs[0x1aa/2] = 0xc000;
        s->regs[8*n+2] = 0x1000;
        s->regs[8*n+3] = 0xfffe;
        (i ? ps1_spu_key : gate_key)(s, n < 16 ? 0x188 : 0x18a, 1u << (n % 16));
    }
    ps1_spu *a = &pair[0].spu, *b = &pair[1].spu;
    for (unsigned frame = 0; frame < 48; ++frame) {
        if (frame == 20) {
            /* The decoder is idle just past the last RAM halfword. */
            if (a->voice[n].addr != 0 || a->voice[n].avail != 13) {
                fprintf(stderr, "missed wrap precondition for voice %u\n", n);
                return 1;
            }
        }
        if (frame == enable) {
            a->regs[0x1a4/2] = b->regs[0x1a4/2] = irq;
            a->regs[0x1aa/2] = b->regs[0x1aa/2] = 0xc040;
        }
        gate_step(pair);
        ps1_spu_voices_step(pair + 1);
        if ((frame == 20 && irq == 0xfffe && !(a->statx & 0x40)) || memcmp(a, b, sizeof *a)) {
            fprintf(stderr, "wrap voice=%u irq=%04x frame=%u STATX gate=%04x candidate=%04x\n",
                    n, irq, frame, a->statx, b->statx);
            return 1;
        }
    }
    return 0;
}

int main(void)
{
    const unsigned addresses[] = {0xfffe, 0xffff, 0, 1};
    for (unsigned n = 0; n < 24; ++n)
        for (unsigned i = 0; i < sizeof addresses / sizeof *addresses; ++i)
            if (wrap(n, addresses[i], 20) || wrap(n, addresses[i], 1)) return 1;
    puts("wrap: 24 voices x 4 IRQ addresses x 2 enable times x 48 frames matched");
    return 0;
}

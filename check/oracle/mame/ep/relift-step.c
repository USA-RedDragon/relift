/**
 * @file relift-step.c
 * @brief Part of relift, MIT licensed. Reads the ep-step script (ep-step.cpp) and
 * runs relift's Enterprise devices (runtime/guests/enterprise) on it,
 * printing the same lines: "dac" whenever the summed left/right levels
 * differ at a 16 T-state sound tick (a port write at a tick's T-state comes
 * after that tick, so its effect shows at the next one), "irq" on every IRQ edge (checked at
 * every tick, scanline and port access), "in" for each IN, and "line" for
 * each scanline drawn.
 */
#include "ep.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static rl_ep m;
static unsigned lh, rh;
static int irq;
static long nline;
static uint64_t lines_seen;

static void check(uint64_t t, bool sound)
{
    unsigned l, r;
    rl_ep_catch_up(&m, t);
    rl_ep_levels(&m, &l, &r);
    if (sound && (l != lh || r != rh)) {
        lh = l;
        rh = r;
        printf("dac %llu %u %u\n", (unsigned long long)t, lh, rh);
    }
    int s = rl_ep_int(&m, t) ? 1 : 0;
    if (s != irq) {
        irq = s;
        printf("irq %llu %d\n", (unsigned long long)t, irq);
    }
    while (lines_seen < m.nick.lines) {
        lines_seen++;
        unsigned row = m.nick.render_line;
        if (row >= RL_NICK_FRAME_H) {
            nline++;
            continue;
        }
        const uint8_t *px = m.frame + (size_t)row * RL_NICK_FRAME_W;
        printf("line %ld %u ", nline++, row);
        for (unsigned x = 0; x < RL_NICK_FRAME_W; x++)
            printf("%02x", px[x]);
        printf("\n");
    }
}

static uint64_t now;

static void run_to(uint64_t t)
{
    while (now < t) {
        uint64_t n = (now / 16u + 1u) * 16u;
        if (n > t)
            n = t;
        now = n;
        check(now, now % RL_EP_TICK_T == 0);
    }
}

int main(void)
{
    if (!rl_ep_init(&m, RL_EP_128, NULL, 0, 0))
        return 2;
    uint8_t *vram = m.ram + m.ram_size - 0x10000u;
    char buf[8192];
    char *script = NULL;
    size_t slen = 0;
    while (fgets(buf, sizeof buf, stdin)) {
        char *h = strchr(buf, '#');
        if (h)
            *h = 0;
        char op[4];
        int used;
        if (sscanf(buf, " %3s%n", op, &used) != 1)
            continue;
        if (!strcmp(op, "v")) {
            char *p = buf + used;
            unsigned long a = strtoul(p, &p, 16);
            for (;;) {
                char *e;
                unsigned long v = strtoul(p, &e, 16);
                if (e == p)
                    break;
                vram[a++ & 0xFFFFu] = (uint8_t)v;
                p = e;
            }
            continue;
        }
        size_t n = strlen(buf);
        script = realloc(script, slen + n + 1);
        memcpy(script + slen, buf, n + 1);
        slen += n;
    }
    for (unsigned i = 0; i < 256; i++) {
        uint8_t c[3];
        rl_nick_colour((uint8_t)i, c);
        printf("pal %02x %02x%02x%02x\n", i, c[0], c[1], c[2]);
    }
    check(0, true);
    char *line = script ? strtok(script, "\n") : NULL;
    for (; line; line = strtok(NULL, "\n")) {
        char op[4];
        unsigned long long t;
        unsigned port, val;
        if (sscanf(line, " %3s %llu", op, &t) != 2)
            continue;
        run_to(t);
        if (!strcmp(op, "o") && sscanf(line, " %*s %*u %x %x", &port, &val) == 2) {
            rl_ep_out(&m, (uint16_t)port, (uint8_t)val, t);
            check(t, false);
        } else if (!strcmp(op, "i") && sscanf(line, " %*s %*u %x", &port) == 1) {
            printf("in %llu %02x %02x\n", t, port & 0xFFu, rl_ep_in(&m, (uint16_t)port, t));
        } else if (!strcmp(op, "e")) {
            break;
        }
    }
    free(script);
    rl_ep_free(&m);
    return 0;
}

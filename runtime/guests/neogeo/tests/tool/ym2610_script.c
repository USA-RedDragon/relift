/**
 * @file ym2610_script.c
 * @brief Runs a YM2610 script on the device and prints each sample, for the
 * comparison with ymfm (check/oracle/ym2610/ym2610-compare.py).
 *
 * One event per line: "<clock> w <port> <byte>" (write port 0..3),
 * "<clock> r <port>" or "<clock> end"; clocks are master clocks and do not
 * decrease. Output: "<left> <right> <ssg>" for each sample, "r <byte>" for
 * each read and "i <0|1>" when the IRQ line changes. Both ADPCM ROMs return
 * ((address * 2654435761) >> 13) & 255.
 */
#include "ym2610.h"

#include <inttypes.h>
#include <stdio.h>

static neogeo_ym2610 dev;

static uint8_t rom(void *user, uint32_t address)
{
    (void)user;
    return (uint8_t)(((uint32_t)(address * 2654435761u)) >> 13);
}

static void flush(void)
{
    neogeo_ym2610_sample s[256];
    size_t n;
    while ((n = neogeo_ym2610_drain(&dev, s, 256)) != 0)
        for (size_t i = 0; i < n; i++)
            printf("%" PRId32 " %" PRId32 " %" PRId32 "\n", s[i].left, s[i].right, s[i].ssg);
}

static void irq(void *user, bool asserted)
{
    (void)user;
    flush();
    printf("i %d\n", asserted ? 1 : 0);
}

int main(void)
{
    neogeo_ym2610_reset(&dev, NULL, rom, rom, irq);
    char line[128];
    while (fgets(line, sizeof line, stdin)) {
        uint64_t t;
        char kind[8];
        unsigned p = 0, v = 0;
        if (sscanf(line, "%" SCNu64 " %7s %u %u", &t, kind, &p, &v) < 2)
            continue;
        if (kind[0] == 'w')
            neogeo_ym2610_write(&dev, t, p, (uint8_t)v);
        else if (kind[0] == 'r') {
            uint8_t r = neogeo_ym2610_read(&dev, t, p);
            flush();
            printf("r %u\n", r);
        } else
            neogeo_ym2610_catch_up(&dev, t);
        flush();
    }
    return 0;
}

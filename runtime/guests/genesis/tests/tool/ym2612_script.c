/**
 * @file ym2612_script.c
 * @brief Runs a YM2612 script on the device and prints each sample, for the
 * comparison with ares (check/oracle/ares/ym2612-compare.py).
 *
 * The script has one event per line: "<n> w <port> <byte>", "<n> r" (the
 * reset line released: the registers power on) or "<n> end", n
 * being the number of samples made before the event (it does not decrease).
 * Usage: genesis_ym2612_script < script
 * Each output line is "<left> <right>".
 */
#include "ym2612.h"

#include <inttypes.h>
#include <stdio.h>

static md_ym2612 dev;

static void flush(void)
{
    int16_t s[512];
    size_t n;
    while ((n = md_ym_drain(&dev, s, 256)) != 0)
        for (size_t i = 0; i < n; i++)
            printf("%d %d\n", s[i * 2], s[i * 2 + 1]);
}

int main(void)
{
    md_ym_reset(&dev);
    char line[128];
    while (fgets(line, sizeof line, stdin)) {
        uint64_t n;
        char kind[8];
        unsigned p = 0, v = 0;
        if (sscanf(line, "%" SCNu64 " %7s %u %u", &n, kind, &p, &v) < 2)
            continue;
        uint64_t now = n * MD_YM_SAMPLE_MCLK;
        while (md_ym_next(&dev) + 1024u * MD_YM_SAMPLE_MCLK <= now) {
            md_ym_catch_up(&dev, md_ym_next(&dev) + 1023u * MD_YM_SAMPLE_MCLK);
            flush();
        }
        if (kind[0] == 'w')
            md_ym_write(&dev, now, p, (uint8_t)v);
        else if (kind[0] == 'r') {
            md_ym_catch_up(&dev, now);
            md_ym_restart(&dev);
        }
        else
            md_ym_catch_up(&dev, now);
        flush();
    }
    return 0;
}

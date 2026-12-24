/**
 * @file t6w28_script.c
 * @brief Runs a T6W28 script on the device and prints each sample, for the
 * comparison with ares (check/oracle/ares/t6w28-compare.py).
 *
 * The script has one event per line: "<clock> l <byte>" (left port), "r"
 * (right port), "a" (left DAC), "b" (right DAC), "s" (the I/O 0xB8 select) or
 * "<clock> end"; clocks are system clocks and do not decrease.
 * Usage: t6w28_script < script. Each output line is the eight attenuations,
 * then the left and right outputs as C hexadecimal floats.
 */
#include "t6w28.h"

#include <inttypes.h>
#include <stdio.h>

static ngp_t6w28 dev;

static void flush(void)
{
    ngp_t6w28_sample s[256];
    size_t n;
    while ((n = ngp_t6w28_drain(&dev, s, 256)) != 0) {
        for (size_t i = 0; i < n; i++) {
            for (unsigned c = 0; c < 8; c++)
                printf("%u ", s[i].att[c]);
            printf("%a %a\n", s[i].left, s[i].right);
        }
    }
}

int main(void)
{
    ngp_t6w28_reset(&dev);
    char line[128];
    while (fgets(line, sizeof line, stdin)) {
        uint64_t t;
        char kind[8];
        unsigned v = 0;
        if (sscanf(line, "%" SCNu64 " %7s %u", &t, kind, &v) < 2)
            continue;
        switch (kind[0]) {
        case 'l':
            ngp_t6w28_write_left(&dev, t, (uint8_t)v);
            break;
        case 'r':
            ngp_t6w28_write_right(&dev, t, (uint8_t)v);
            break;
        case 'a':
            ngp_t6w28_write_dac_left(&dev, t, (uint8_t)v);
            break;
        case 'b':
            ngp_t6w28_write_dac_right(&dev, t, (uint8_t)v);
            break;
        case 's':
            ngp_t6w28_select(&dev, t, (uint8_t)v);
            break;
        default:
            ngp_t6w28_catch_up(&dev, t);
            break;
        }
        flush();
    }
    return 0;
}

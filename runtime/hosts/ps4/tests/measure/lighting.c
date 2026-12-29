#include "dispatch.h"

#define PREFIX "lighting"
#define GROUPS 30

static void inputs(unsigned g, unsigned i, uint32_t *c)
{
    static const uint32_t lit[][3] = {
        {0x3f000000, 0xff7fffff, 0x3f800000}, {0x3f000000, 0xff800000, 0x3f800000},
        {0x3f000000, 0x7fc12345, 0x3f800000}, {0x3f000000, 0x7f812345, 0x3f800000},
        {0x3f000000, 0xff7ffffe, 0x3f800000}, {0x3f800000, 0x40000000, 0x7fc12345},
        {0x3f800000, 0x40000000, 0xffc12345}, {0x3f800000, 0x40000000, 0x7f812345},
        {0x3f800000, 0x40000000, 0xff812345}, {0x3f800000, 0x40000000, 0x7f800000},
        {0x3f800000, 0x40000000, 0xff800000}, {0x3f800000, 0x40000000, 0x00800000},
        {0x3f800000, 0x40000000, 0x80800000}, {0x7f7fffff, 0x40000000, 0x3f800000},
        {0xff7fffff, 0x40000000, 0x3f800000}, {0, 0x7f800000, 0x3f800000},
        {0, 0xff800000, 0x3f800000}, {0x7f800000, 0, 0x3f800000},
        {0xff800000, 0, 0x3f800000}, {0x3f800000, 0x7f800000, 0x3f800000},
        {0x7fc12345, 0, 0x3f800000}
    };
    static const uint32_t fract[] = {
        0x80800001, 0x81000000, 0xb2ffffff, 0xb3000000, 0xb3000001, 0xb3800000, 0x807fffff
    };
    c[0] = 0x150;
    c[1] = 0x3f800000;
    c[2] = 0x40000000;
    c[3] = 0x3f800000;
    c[4] = 0;
    if (!i) return;
    if (g < 24) {
        for (unsigned j = 0; j < 3; ++j) c[1 + j] = lit[g % 3 * 7 + i - 1][j];
        c[4] = g / 3;
    } else if (g < 26) {
        c[0] = g == 24 ? 0x20 : 0x1a0;
        c[1] = fract[i - 1];
        c[2] = c[3] = 0;
    } else {
        c[0] = 0x144 + g - 26;
        c[1] = g == 26 ? 0x3f800000 : 0;
        c[2] = 0;
        c[3] = g == 29 ? 0x80000000 : g == 26 ? 0 : 0xbf800000;
        c[4] = i;
    }
}

#include "readings.h"

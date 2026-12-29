#include "dispatch.h"

#define PREFIX "unordered"
#define GROUPS 8
#define CUSTOM_PROGRAM

static void inputs(unsigned g, unsigned i, uint32_t *c)
{
    static const unsigned pair[8][2] = {
        {0, 0}, {0, 1}, {2, 0}, {0, 2}, {3, 0}, {0, 3}, {2, 2}, {3, 2}
    };
    static const uint32_t value[2][4] = {
        {0x3f800000, 0x40000000, 0x7fc12345, 0x7f812345},
        {0x3ff00000, 0x40000000, 0x7ff81234, 0x7ff01234}
    };
    c[0] = (g >> 1) * 16 + (i ? 8 : 2);
    c[1] = value[g >> 2][pair[i][0]];
    c[2] = value[g >> 2][pair[i][1]];
    c[3] = 0;
    c[4] = g & 1;
}

_Static_assert(5 + 8 * 14 + 6 <= 128, "slot size");

static void program(unsigned g, uint32_t *p)
{
    *p++ = 0x7e0202ff;
    *p++ = 0x61420000 + g;
    *p++ = 0xe0700020;
    *p++ = 0x80000100;
    *p++ = 0xbf8c0000;
    for (unsigned i = 0; i < 8; ++i) {
        uint32_t c[5];
        inputs(g, i, c);
        for (unsigned j = 0; j < 2; ++j) {
            *p++ = 0x7e000280 | (j << 18);
            *p++ = 0x7e0202ff | (j << 18);
            *p++ = c[j + 1];
        }
        uint32_t src = g < 4 ? 0x20701 : 0x20500;
        *p++ = (c[4] ? 0xd000006a : 0x7c000000 | (src & 0x1ffff)) | (c[0] << 17);
        *p++ = c[4] ? src : 0xbf800000;
        *p++ = 0xbf800004;
        *p++ = 0xbefe0481;
        *p++ = 0x7e00026a;
        *p++ = 0xe0700000 | (i << 2);
        *p++ = 0x80000000;
        *p++ = 0xbf8c0000;
    }
    *p++ = 0x7e0202ff;
    *p++ = 0x62430000 + g;
    *p++ = 0xe0700024;
    *p++ = 0x80000100;
    *p++ = 0xbf8c0000;
    *p = 0xbf810000;
}

#include "readings.h"

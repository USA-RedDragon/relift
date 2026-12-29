#include "dispatch.h"

#define PREFIX "vectors"
#define GROUPS 7

static void inputs(unsigned g, unsigned i, uint32_t *c)
{
    static const uint32_t cube[][3] = {
        {0x3f800000, 0x3e800000, 0x3f000000}, {0xbf800000, 0, 0x80000000},
        {0x80000000, 0x3f800000, 0}, {0, 0xbf800000, 0},
        {0, 0x80000000, 0x3f800000}, {0, 0, 0xbf800000},
        {0x3f800000, 0xbf800000, 0}, {0x3f800000, 0xbf800000, 0x3f800000}
    };
    static const uint32_t fract[] = {
        0x3f800000, 0x80800000, 0, 0x80000000, 0xbf800000, 0x00800000, 0xbf400000, 0x3f400000
    };
    static const uint32_t lit[][3] = {
        {0x3f800000, 0x40000000, 0x3f800000}, {0x3f800000, 0x40000000, 0},
        {0x3f800000, 0x40000000, 0x80000000}, {0x3f800000, 0x40000000, 0xbf800000},
        {0xbf800000, 0x40000000, 0x3f800000}, {0x80000000, 0x40000000, 0x3f800000},
        {0x80000000, 0x40000000, 0x3f800000}, {0x80000000, 0x40000000, 0x3f800000}
    };
    c[0] = g < 4 ? 0x144 + g : g == 4 ? 0x20 : g == 5 ? 0x1a0 : 0x150;
    for (unsigned k = 0; k < 3; ++k)
        c[k + 1] = g < 4 ? cube[i][k] : g == 6 ? lit[i][k] : k ? 0 : fract[i];
    c[4] = g == 6 && i >= 6 ? (i == 6 ? 1 : 3) : 0;
}

#include "readings.h"

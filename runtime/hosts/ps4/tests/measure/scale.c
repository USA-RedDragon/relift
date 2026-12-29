#include "dispatch.h"

#define PREFIX "scale"
#define GROUPS 16

static void inputs(unsigned g, unsigned i, uint32_t *c)
{
    static const uint32_t ops[] = {0x103, 0x104, 0x105, 0x108, 0x10d, 0x10e, 0x10f, 0x110};
    uint32_t x = g & 1 ? 0x00800000 : 0x80800000;
    unsigned op = ops[g / 2];
    c[0] = op;
    c[1] = op == 0x105 ? 0 : x;
    c[2] = op == 0x105 ? x : op < 0x108 ? 0 : op == 0x10e || op == 0x110 ? 0xbf800000 : 0x3f800000;
    c[3] = 0;
    c[4] = i;
}

#include "readings.h"

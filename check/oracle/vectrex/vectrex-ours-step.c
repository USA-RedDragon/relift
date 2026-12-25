#include <stdio.h>
#include <string.h>

#include "vectrex.h"

static vectrex m;
static vectrex_segment segs[1 << 16];
static uint8_t sys[VECTREX_SYS_SIZE];

int main(void)
{
    char cmd[16];
    unsigned long long cycle;
    unsigned reg, value;
#ifdef VECTREX_TICKS_PER_CLOCK
    printf("Q %d\n", VECTREX_TICKS_PER_CLOCK);
#endif
    if (vectrex_init(&m, sys, sizeof sys, NULL, 0, segs, sizeof segs / sizeof segs[0]) != 0)
        return 1;
    while (scanf("%15s", cmd) == 1) {
        if (cmd[0] == 'w') {
            if (scanf("%llu %u %u", &cycle, &reg, &value) != 3)
                return 1;
            vectrex_write(&m, (uint16_t)(0xD000u + (reg & 15u)), (uint8_t)value, cycle);
        } else if (cmd[0] == 'e') {
            if (scanf("%llu", &cycle) != 1)
                return 1;
            vectrex_catch_up(&m, cycle);
            for (size_t i = 0; i < m.beam.count; i++) {
                const vectrex_segment *s = &segs[i];
                printf("S %d %d %d %d %u %llu %llu\n", s->x0, s->y0, s->x1, s->y1, s->brightness, (unsigned long long)s->start,
                       (unsigned long long)s->end);
            }
            printf("E %llu\n", cycle);
        } else {
            return 1;
        }
    }
    return 0;
}

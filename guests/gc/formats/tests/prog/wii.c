/* The UART marker is emitted only after the libogc flush and both checks. */
#include <ogc/cache.h>
#include "exi_uart.h"

/* libogc's __eabi hook expects the program's constructor list here. */
void __init(void) {}

int main(void)
{
    volatile u32 *cached = (volatile u32 *)0x90008000;
    volatile u32 *uncached = (volatile u32 *)0xd0008000;
    volatile u32 *timer = (volatile u32 *)0xcd800010;
    u32 start = *timer;
    *cached = 0x57494921;
    DCFlushRangeNoSync((void *)cached, 32);
    __asm__ volatile("sync" ::: "memory");
    for (u32 i = 0; i < 1024; ++i) {
        if (*uncached == 0x57494921 && *timer != start) {
            out_s("Wii main: MEM2 timer ok\n");
            return 0;
        }
    }
    out_s("Wii failure\n");
    return 1;
}

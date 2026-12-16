/* The UART marker is emitted only after the libogc flush and both checks. */
#include <ogc/cache.h>
#include "exi_uart.h"

/* libogc's __eabi hook expects the program's constructor list here. */
void __init(void) {}

static int open_device(const char *path)
{
    volatile u32 *msg = (volatile u32 *)0x90009000;
    volatile u32 *ipc = (volatile u32 *)0xcd000000;
    msg[0] = 1;
    msg[1] = ~0u;
    msg[2] = 0;
    msg[3] = (u32)path & 0x3fffffff;
    msg[4] = 0;
    DCFlushRangeNoSync((void *)path, 32);
    DCFlushRangeNoSync((void *)msg, 32);
    __asm__ volatile("sync" ::: "memory");
    ipc[0] = 0x10009000;
    ipc[1] = 1;
    for (u32 i = 0; i < 10000; ++i) {
        u32 status = ipc[1];
        if (status & 2) ipc[1] = 2;
        if (status & 4) {
            u32 reply = ipc[2];
            ipc[1] = 4;
            ipc[1] = 8;
            DCInvalidateRange((void *)msg, 32);
            if (reply == 0x10009000 && msg[0] == 8 && msg[2] == 1) return (int)msg[1];
            return -2;
        }
    }
    return -1;
}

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
            if (open_device("/dev/fs") != 0 || open_device("/dev/di") != 1) {
                out_s("Wii IOS failed\n");
                return 1;
            }
            out_s("Wii main: MEM2 timer ok, IOS fs di ok\n");
            return 0;
        }
    }
    out_s("Wii failure\n");
    return 1;
}

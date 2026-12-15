/* Boot from the disc; find the file through the boot-time FST, not a baked-in offset. */
#include <gccore.h>
#include <ogc/dvd.h>
#include <stdio.h>
#include <string.h>

static unsigned char data[32] ATTRIBUTE_ALIGN(32);

int main(void)
{
    SYS_STDIO_Report(true);
    DVD_Init();
    const u32 *fst = *(const u32 *volatile *)0x80000038;
    printf("disc id=%.4s fst=%08x\n", (char *)0x80000000, (unsigned)fst);
    fflush(stdout);
    if (fst && fst[2] == 2 && !strcmp((const char *)(fst + 6) + fst[3], "n4.txt")) {
        dvdcmdblk block = {0};
        DVD_Reset(DVD_RESETNONE);
        int n = DVD_ReadPrio(&block, data, sizeof data, fst[4], 2);
        printf("disc %s bytes=%d file=%.16s\n", n == 32 && !memcmp(data, "relift-disc", 11) ? "PASS" : "FAIL", n, data);
        fflush(stdout);
    }
    for (;;) VIDEO_WaitVSync();
}

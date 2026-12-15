/* Load our devkitPPC REL twice, with opposite HA carries. Only the subset
 * of OSLink used by module.s: self-import, one executable, one datum. */
#include "exi_uart.h"

__asm__(".pushsection .rodata\n.balign 4\n.globl image\nimage:\n"
        ".incbin \"module.rel\"\n.globl image_end\nimage_end:\n.popsection");
extern const u8 image[], image_end[];
static volatile u32 *const list = (volatile u32 *)0x800030c8;

static __attribute__((noinline)) void run(u32 base)
{
    u8 *bytes = (u8 *)base;
    for (u32 i = 0; i < (u32)(image_end - image); ++i)
        bytes[i] = image[i];
    u32 *h = (u32 *)bytes;
    u32 *sec = (u32 *)(h[4] += base);
    sec[2] += base;
    sec[4] += base;
    sec[6] = base + 0x100;
    *(u32 *)sec[6] = 0;
    u32 text = sec[2] & ~1u;
    h[13] += text;
    u32 *imp = (u32 *)(h[10] += base);
    u8 *r = (u8 *)(imp[1] += base);
    u32 p = 0;
    for (; r[2] != 203; r += 8) {
        p += *(unsigned short *)r;
        u32 addr = (sec[2 * r[3]] & ~1u) + *(u32 *)(r + 4);
        if (r[2] == 202)
            p = addr;
        else if (r[2] == 6)
            *(unsigned short *)p = (addr + 0x8000) >> 16;
        else if (r[2] == 4)
            *(unsigned short *)p = addr;
    }
    list[0] = list[1] = base;
    for (u32 i = text & ~31u; i < text + sec[3]; i += 32)
        __asm__ volatile("dcbst 0,%0; sync; icbi 0,%0; isync" :: "r"(i) : "memory");
    u32 value = ((u32 (*)(void))h[13])();
    out_s("REL ");
    out_hex(base);
    out_s(" result ");
    out_hex(value);
    out_c('\n');
    list[0] = list[1] = 0;
}

void main_(void)
{
    run(0x80010000);
    run(0x80018000);
    for (;;)
        ;
}

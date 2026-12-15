/* Freestanding GameCube apploader for the homebrew disc probe. BS2 supplies
 * the reads; load the boot header, DOL header, sections and FST in order. */
typedef unsigned int u32;
static volatile u32 *const boot = (volatile u32 *)0x81210000;
static volatile u32 *const dol = (volatile u32 *)0x81211000;
static volatile u32 *const step = (volatile u32 *)0x81212000;

void init(void (*report)(const char *, ...))
{
    *step = 0;
    report("N4 boot\n");
}

int load(u32 *addr, u32 *size, u32 *offset)
{
    while (*step < 21) {
        u32 i = (*step)++;
        if (!i) {
            *addr = (u32)boot;
            *size = 32;
            *offset = 0x420;
        } else if (i == 1) {
            *addr = (u32)dol;
            *size = 256;
            *offset = boot[0];
        } else if (i == 20) {
            *addr = 0x81700000;
            *size = boot[2];
            *offset = boot[1];
        } else {
            i -= 2;
            if (!dol[36 + i]) continue;
            *addr = dol[18 + i];
            *size = dol[36 + i];
            *offset = boot[0] + dol[i];
        }
        return 1;
    }
    return 0;
}

u32 finish(void)
{
    *(volatile u32 *)0x80000034 = 0x81700000;
    *(volatile u32 *)0x80000038 = 0x81700000;
    *(volatile u32 *)0x8000003c = boot[3];
    return dol[56];
}

void entry(u32 *a, u32 *b, u32 *c)
{
    *a = (u32)init;
    *b = (u32)load;
    *c = (u32)finish;
}

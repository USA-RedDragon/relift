/* Count background VRAM lookups in the instrumented production VDP. */
#include "vdp.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static sms_vdp bulk, dot;
static uintptr_t lookup;
static unsigned reads;
void __cyg_profile_func_enter(void *fn, void *caller)
{
    (void)caller;
    if ((uintptr_t)fn == lookup)
        ++reads;
}
void __cyg_profile_func_exit(void *fn, void *caller) { (void)fn; (void)caller; }

int main(int argc, char **argv)
{
    assert(argc == 2);
    lookup = (uintptr_t)strtoull(argv[1], NULL, 16);
    assert(lookup);
    sms_vdp_reset(&bulk, SMS_VDP_MS, 2, false);
    bulk.display = 1;
    bulk.video_mode = 8;
    bulk.name_table = 14;
    bulk.sprite_attr = 0x7e;
    for (unsigned i = 0; i < sizeof bulk.vram; ++i)
        bulk.vram[i] = (uint8_t)(i * 79 + (i >> 6));
    bulk.vram[0x3f00] = 0xd0;
    for (unsigned i = 0; i < 32; ++i)
        bulk.cram[i] = (uint16_t)i;
    dot = bulk;
    sms_vdp_run(&bulk, 188);
    bulk.vram[4] ^= 0xff;
    bulk.hscroll = 8;
    sms_vdp_run(&bulk, SMS_VDP_LINE + 511);
    unsigned bulk_reads = reads;
    reads = 0;
    for (unsigned h = 0; h <= SMS_VDP_LINE + 511; ++h) {
        if (h == 189) {
            dot.vram[4] ^= 0xff;
            dot.hscroll = 8;
        }
        sms_vdp_run(&dot, h);
    }
    assert(memcmp(bulk.pixels, dot.pixels, sizeof bulk.pixels) == 0);
    assert(bulk.collision == dot.collision);
    printf("bulk %u; dots %u\n", bulk_reads, reads);
    return !bulk_reads || bulk_reads >= reads;
}

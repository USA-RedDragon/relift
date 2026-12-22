#include "gba_int.h"
#include <stdio.h>
#include <string.h>

__attribute__((export_name("relift_width"))) int width(void) { return 1; }
__attribute__((export_name("relift_height"))) int height(void) { return 1; }
__attribute__((export_name("relift_frame_ms"))) int frame_ms(void) { return 16; }
int main(void) {
    static rl_gba g;
    static unsigned char sram[32768];
    g.save.kind = RL_GBA_SAVE_SRAM;
    g.save.data = sram;
    g.save.len = g.save.cap = sizeof sram;
    memset(sram, 0xff, sizeof sram);
    sram[0] = 90;
    gba_save_touch(&g.save, 0);
    if (!rl_gba_save_dirty(&g) || rl_gba_save_write(&g, "/data/cart.sav") != -1 || !rl_gba_save_dirty(&g)) return 1;
    if (rl_gba_save_write(&g, "/data/cart.sav") != 0 || rl_gba_save_dirty(&g)) return 2;
    puts("real GBA dirty retained on failure, cleared after retry");
    return 0;
}

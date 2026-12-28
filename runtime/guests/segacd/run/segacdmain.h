#ifndef RELIFT_SEGACD_MAIN_H
#define RELIFT_SEGACD_MAIN_H

#include "segacd/machine.h"

#define SEGACD_DISC_RAW_BYTES 2352u
#define SEGACD_DISC_SUB_BYTES 96u
#define SEGACD_DISC_STRIDE (SEGACD_DISC_RAW_BYTES + 1u + SEGACD_DISC_SUB_BYTES)
#define SEGACD_DISC_SUB_PRESENT 1
#define SEGACD_DISC_EDC_VERIFIED 2
#define SEGACD_DISC_EDC_MISMATCH 4
#define SEGACD_DISC_FLAGS (SEGACD_DISC_SUB_PRESENT | SEGACD_DISC_EDC_VERIFIED | SEGACD_DISC_EDC_MISMATCH)

typedef struct segacd_program {
    const uint8_t *bios;
    const uint8_t *cart;
    uint32_t cart_size;
    const rl_unit *const *main_units;
    const rl_unit *const *sub_units;
    const rl_unit *z80_unit;
    uint32_t main_count, sub_count;
    const rl_rc_table *main_code, *sub_code;
    uint32_t main_code_end, sub_code_end;
    uint32_t later_base, later_end;
    const segacd_toc *toc;
    const char *disc_asset;
    const char *title;
    const char *id;
    bool pal, japan;
} segacd_program;

int segacd_main(const segacd_program *program, int argc, char **argv);

#endif

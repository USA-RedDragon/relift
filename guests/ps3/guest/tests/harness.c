/**
 * @file harness.c
 * @brief The end-to-end harness of the PS3 test: runs the PPU ELF named by
 * argv[1] with argv[2] as the folder that holds dev_hdd0, over the lifted
 * PPU unit and the lifted SPU units RL_PS3_SPU_UNITS names (a comma list
 * of unit symbols; undefined for a program without SPU images). The program's exit status is the process's.
 */
#include "ps3.h"

#include <stdio.h>
#include <stdlib.h>

extern const rl_unit rl_unit_ps3;
#ifdef RL_PS3_SPU_UNITS
extern const rl_unit RL_PS3_SPU_UNITS;
#endif

int main(int argc, char **argv)
{
    if (argc < 3)
        return 2;
    FILE *f = fopen(argv[1], "rb");
    if (!f)
        return 2;
    static uint8_t bytes[16u << 20];
    size_t len = fread(bytes, 1, sizeof bytes, f);
    fclose(f);
#ifdef RL_PS3_SPU_UNITS
    const rl_unit *const spu[] = {&RL_PS3_SPU_UNITS, NULL};
#else
    const rl_unit *const spu[] = {NULL};
#endif
    return rl_ps3_run(&rl_unit_ps3, spu, bytes, len, argv[2]);
}

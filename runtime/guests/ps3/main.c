/**
 * @file main.c
 * @brief The start of a program `relift build` made: reads the folder options and runs the embedded ELF over its
 * lifted units.
 */
#include "ps3.h"

#include <stdio.h>
#include <string.h>

int rl_ps3_main(const rl_ps3_program *p, int argc, char **argv)
{
    const char *root = p->root, *bdvd = p->bdvd;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--root") && i + 1 < argc)
            root = argv[++i];
        else if (!strcmp(argv[i], "--dev-bdvd") && i + 1 < argc)
            bdvd = argv[++i];
        else {
            fprintf(stderr, "ps3: unknown option %s (options: --root DIR, --dev-bdvd DIR)\n", argv[i]);
            return 2;
        }
    }
    if (!rl_ps3_fs_mount_bdvd(bdvd && *bdvd ? bdvd : NULL))
        return 64;
    return rl_ps3_run(p->ppu, p->spu, p->elf, p->elf_len, root);
}

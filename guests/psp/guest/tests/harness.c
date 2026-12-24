/**
 * @file harness.c
 * @brief The end-to-end harness of the PSP tests: copies the relocated module
 * image named by argv[1] to the address argv[2], registers the lifted unit
 * and runs the entry argv[3] with gp argv[4] headless on the high-level
 * firmware, with the directory argv[5] (the current directory when absent)
 * mounted as host0:, ms0:, umd0: and disc0:. What the program writes to
 * stdout goes to this process's stdout byte for byte; sceKernelExitGame ends
 * the process with its status.
 */
#include "psp.h"

#include <stdio.h>
#include <stdlib.h>

extern const rl_unit rl_unit_psp;

static const rl_guest_desc guest = {.name = "psp", .page_size = 0x1000, .address_bits = 32, .tick_hz = 222000000};

int main(int argc, char **argv)
{
    if (argc < 5)
        return 2;
    FILE *f = fopen(argv[1], "rb");
    if (!f)
        return 2;
    static uint8_t bytes[RL_PSP_RAM_SIZE];
    size_t len = fread(bytes, 1, sizeof bytes, f);
    fclose(f);
    uint32_t base = (uint32_t)strtoul(argv[2], NULL, 0);
    uint32_t entry = (uint32_t)strtoul(argv[3], NULL, 0);
    uint32_t gp = (uint32_t)strtoul(argv[4], NULL, 0);
    if (rl_core_init(&guest, rl_allegrex_cpu()) != 0)
        return 3;
    rl_psp *m = rl_psp_create();
    if (!m || !rl_psp_load_image(m, base, bytes, len))
        return 5;
    const char *root = argc > 5 ? argv[5] : ".";
    static const char *const devs[] = {"host0:", "ms0:", "umd0:", "disc0:"};
    for (unsigned i = 0; i < sizeof devs / sizeof devs[0]; i++)
        if (!rl_psp_mount(m, devs[i], root))
            return 5;
    int r = rl_psp_run_unit(m, entry, gp, &rl_unit_psp);
    fflush(stdout);
    fprintf(stderr, "psprun: the program returned (%d) without sceKernelExitGame\n", r);
    return 6;
}

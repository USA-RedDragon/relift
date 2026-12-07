/**
 * @file harness.c
 * @brief The end-to-end harness of the PS2 tests: loads the EE ELF named by
 * argv[1] into the machine, registers the lifted unit and runs it headless
 * on the high-level kernel. What the program writes to stdout through the
 * IOP's fileio server goes to this process's stdout byte for byte; the
 * program's Exit ends the process with its code.
 */
#include "ps2.h"

#include <stdio.h>
#include <stdlib.h>

extern const rl_unit rl_unit_ps2;

static const rl_guest_desc guest = {.name = "ps2", .page_size = 0x1000, .address_bits = 32, .tick_hz = 294912000};

int main(int argc, char **argv)
{
    if (argc < 2)
        return 2;
    FILE *f = fopen(argv[1], "rb");
    if (!f)
        return 2;
    static uint8_t bytes[8u << 20];
    size_t len = fread(bytes, 1, sizeof bytes, f);
    fclose(f);
    if (rl_core_init(&guest, rl_r5900_cpu()) != 0)
        return 3;
    rl_units_reset();
    const rl_unit *list[] = {&rl_unit_ps2};
    if (rl_units_register(list, 1) != 0)
        return 4;
    rl_ee *m = rl_ee_create();
    uint32_t entry = 0;
    if (!m || !rl_ee_load_elf(m, bytes, len, &entry))
        return 5;
    int r = rl_ee_run(m, entry);
    fflush(stdout);
    fprintf(stderr, "ps2run: the program returned (%d) without Exit\n", r);
    return 6;
}

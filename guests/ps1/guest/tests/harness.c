/**
 * @file harness.c
 * @brief The end-to-end harness of the PS1 tests: loads the PS-EXE named by
 * argv[1] into the machine, inserts the disc whose cue sheet argv[2] names
 * if given, registers the lifted unit, runs it until it stores the
 * marker 0xC0FFEE to 0x1F801008, then prints the three words it stored at
 * 0x1F801000, 0x1F801004 and 0x1F801008 (the memory control registers hold
 * what the program writes there).
 */
#include "ps1run.h"

#include <stdio.h>
#include <stdlib.h>

extern const rl_unit rl_unit_ps1;

static rl_ps1 *g_m;

static void report(void)
{
    uint32_t v[3] = {0, 0, 0};
    for (int i = 0; i < 3; i++)
        rl_ps1_read(g_m, 0x1F801000u + 4u * (uint32_t)i, 4, &v[i]);
    printf("run: %u %u 0x%X\n", v[0], v[1], v[2]);
    fflush(stdout);
}

static const rl_guest_desc guest = {.name = "ps1", .page_size = 0x1000, .address_bits = 32, .tick_hz = 33868800};

int main(int argc, char **argv)
{
    if (argc < 2)
        return 2;
    FILE *f = fopen(argv[1], "rb");
    if (!f)
        return 2;
    static uint8_t bytes[1 << 20];
    size_t len = fread(bytes, 1, sizeof bytes, f);
    fclose(f);
    if (rl_core_init(&guest, rl_r3000a_cpu()) != 0)
        return 3;
    rl_units_reset();
    const rl_unit *list[] = {&rl_unit_ps1};
    if (rl_units_register(list, 1) != 0)
        return 4;
    rl_ps1 *m = rl_ps1_create();
    rl_ps1_exe x;
    if (!m || !rl_ps1_load_exe(m, bytes, len, &x))
        return 5;
    rl_ps1_disc *disc = NULL;
    if (argc > 2) {
        char err[256];
        disc = rl_ps1_disc_open_cue(argv[2], err, sizeof err);
        if (!disc) {
            fprintf(stderr, "%s\n", err);
            return 7;
        }
    }
    rl_ps1_set_disc(m, disc);
    g_m = m;
    rl_at_process_exit(report);
    rl_ps1_run r;
    if (rl_ps1_run_init(&r, m, &x) != 0)
        return 6;
    r.stop_on = true;
    r.stop_addr = 0x1F801008u;
    r.stop_value = 0xC0FFEEu;
    rl_ps1_run_start(&r);
    report();
    rl_ps1_run_free(&r);
    rl_ps1_destroy(m);
    rl_ps1_disc_close(disc);
    return 0;
}

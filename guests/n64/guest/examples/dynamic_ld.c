#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include "cpu.h"

extern const rl_unit ld_test_unit;

int main(int argc, char **argv)
{
    if (argc < 3 || argc > 4)
        return 2;
    const uint64_t entry = UINT64_C(0xffffffff80001000);
    static const rl_guest_desc guest = {.name = "n64-load-delay-probe", .page_size = 0x1000,
                                       .address_bits = 32, .tick_hz = RL_N64_HZ};
    static uint8_t rom[0x102000];
    FILE *f = fopen(argv[1], "rb");
    if (!f || fread(rom, 1, sizeof rom, f) != sizeof rom || fclose(f))
        return 2;
    uint64_t hash = UINT64_C(0xcbf29ce484222325);
    for (unsigned i = 0; i < 0x4c; ++i)
        hash = (hash ^ rom[0x1000 + i]) * UINT64_C(0x100000001b3);
    static const uint64_t reads[0x4c / 4] = {[0x20 / 4] = 1u << 1, [0x40 / 4] = 1u << 4};
    const rl_n64_code code = {.unit = 0, .source = 0, .offset = 0x1000, .len = 0x4c, .link = entry, .hash = hash, .load_reads = reads};
    static const rl_unit *units[] = {&ld_test_unit};
    if (rl_core_init(&guest, rl_mips_cpu()) != 0)
        return 2;
    rl_n64 *m = rl_n64_create(rom, sizeof rom);
    rl_n64_run run;
    if (!m || rl_n64_code_init(m, units, 1, &code, 1) || rl_n64_run_init(&run, m, 6102, 0x80001000u))
        return 2;
    char why[200];
    if (!rl_n64_code_check(m, entry, why, sizeof why) || !rl_n64_code_check(m, entry + 0x20, why, sizeof why) ||
        !rl_n64_code_check(m, entry + 0x40, why, sizeof why))
        return 2;
    if (argc == 4 && argv[3][0] == 'g')
        run.c->cp0_watch_lo = 0x4002;
    else if (argc == 4)
        rl_n64_rdram(m)[0x1020u ^ 3u] ^= 0xffu;
    uint64_t to = entry + strtoul(argv[2], NULL, 16);
    run.c->r[1] = to;
    run.c->r[2] = UINT64_C(0xffffffff80003000);
    run.c->r[4] = 0x12345678;
    rl_n64_write(m, 0x3000, 4, 0x12345678);
    int rc = rl_n64_run_start(&run);
    uint64_t cycles = rl_sched_cycles(run.k);
    uint64_t got = run.c->r[5], overwritten = run.c->r[1];
    rl_n64_run_free(&run);
    rl_n64_destroy(m);
    if (rc || got != 0x12345678 || overwritten != 0x12345678)
        return 2;
    printf("LD_CYCLES %s %" PRIu64 "\n", argv[2], cycles);
    return 0;
}

/**
 * @file vsu-replay.c
 * @brief Plays a log of VSU writes ("clock address value" lines, VSU clocks
 * of 5 MHz from power on, as patches/0006-vsu-dump.patch writes them) into
 * relift's VSU (runtime/guests/vb/vsu.c) at the same clocks, and writes the
 * channel sums of every output sample from power on as 16-bit little-endian
 * left and right pairs, like the dump. With the writes at the same clocks
 * the two streams differ only where the two VSU models do.
 *
 * Usage: vsu-replay WRITES SAMPLES OUT
 */
#include "vsu.h"

#include <stdio.h>
#include <stdlib.h>

static vb_vsu g_u;

static void drain(FILE *out)
{
    int16_t pcm[2 * 512];
    uint16_t sums[2 * 512];
    size_t n;
    while ((n = vb_vsu_take(&g_u, pcm, sums, 512)) > 0) {
        uint8_t le[4 * 512];
        for (size_t i = 0; i < 2 * n; i++) {
            le[2 * i] = (uint8_t)sums[i];
            le[2 * i + 1] = (uint8_t)(sums[i] >> 8);
        }
        fwrite(le, 1, 4 * n, out);
    }
}

static void run_to(FILE *out, uint64_t tick)
{
    while (g_u.tick < tick) {
        uint64_t step = tick - g_u.tick;
        if (step > 1000)
            step = 1000;
        vb_vsu_run(&g_u, step * VB_VSU_TICK_CLOCKS);
        drain(out);
    }
}

int main(int argc, char **argv)
{
    if (argc != 4) {
        fprintf(stderr, "usage: vsu-replay WRITES SAMPLES OUT\n");
        return 2;
    }
    FILE *in = fopen(argv[1], "r");
    FILE *out = fopen(argv[3], "wb");
    if (!in || !out) {
        fprintf(stderr, "vsu-replay: cannot open %s or %s\n", argv[1], argv[3]);
        return 2;
    }
    uint64_t samples = strtoull(argv[2], NULL, 10);
    vb_vsu_reset(&g_u);
    unsigned long long tick;
    unsigned addr, value;
    while (fscanf(in, "%llu %x %x", &tick, &addr, &value) == 3) {
        run_to(out, tick);
        vb_vsu_write(&g_u, addr, (uint8_t)value);
    }
    run_to(out, samples * VB_VSU_SAMPLE_TICKS);
    drain(out);
    fclose(in);
    return fclose(out) ? 1 : 0;
}

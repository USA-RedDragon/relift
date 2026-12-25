/**
 * @file apu_script.c
 * @brief Runs an APU script on the device and prints each CPU cycle, for the
 * comparison with ares (check/oracle/ares/apu-compare.py).
 *
 * The script has one event per line: "<cycle> w <address> <byte>" (register
 * write), "<cycle> r" ($4015 read with open bus 0x20), "<cycle> d" (a CPU
 * read that services a pending DMC fetch) or "<cycle> end". Cycles do not
 * decrease. Usage: apu_script [--pal] < script
 * Each cycle prints "<pulse> <triangle> <noise> <dmc> <mix> <irq>", each read
 * "R <status> <irq>" and each DMA "D <cycles stolen>".
 */
#include "apu.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

static rl_nes_apu dev;

static void sink(void *ctx, const rl_nes_apu_sample *s)
{
    (void)ctx;
    printf("%u %u %u %u %d %u\n", s->pulse, s->triangle, s->noise, s->dmc, s->mix, rl_nes_apu_irq_pending(&dev) ? 1u : 0u);
}

static uint8_t memory(void *ctx, uint16_t address)
{
    (void)ctx;
    return (uint8_t)((address * 31 + 7) ^ (address >> 8));
}

int main(int argc, char **argv)
{
    rl_nes_apu_init(&dev, argc > 1 && strcmp(argv[1], "--pal") == 0 ? RL_NES_APU_PAL : RL_NES_APU_NTSC);
    rl_nes_apu_set_sink(&dev, sink, NULL);
    char line[128];
    while (fgets(line, sizeof line, stdin)) {
        uint64_t t;
        char kind[8];
        unsigned a = 0, v = 0;
        if (sscanf(line, "%" SCNu64 " %7s %x %x", &t, kind, &a, &v) < 2)
            continue;
        rl_nes_apu_run_to(&dev, t);
        if (kind[0] == 'w') {
            rl_nes_apu_write(&dev, (uint16_t)a, (uint8_t)v, t);
        } else if (kind[0] == 'r') {
            uint8_t d = rl_nes_apu_read_status(&dev, 0x20, t);
            printf("R %u %u\n", d, rl_nes_apu_irq_pending(&dev) ? 1u : 0u);
        } else if (kind[0] == 'd') {
            printf("D %u\n", rl_nes_apu_dmc_dma(&dev, t, memory, NULL));
        }
    }
    return 0;
}

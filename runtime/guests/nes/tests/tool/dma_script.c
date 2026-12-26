/**
 * @file dma_script.c
 * @brief Runs a CPU bus script on the machine and prints each CPU cycle's bus
 * access, for the comparison with ares (check/oracle/ares/dma-compare.py).
 *
 * The script has one operation per line: "r <address>" (a CPU read), "w
 * <address> <byte>" (a CPU write) or "end"; they run back to back from cycle
 * 0. A tracing cartridge on the bus reports every access, the DMA unit's
 * included. Usage: dma_script [--pal] < script
 * Each cycle prints "<cycle> R <address>" or "<cycle> W <address> <byte>" and
 * each operation "O <cycles taken>".
 */
#include "machine.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

static rl_nes_machine m;

static uint8_t trace_read(rl_nes_cart *c, uint16_t address, uint8_t open_bus)
{
    (void)c;
    (void)open_bus;
    printf("%" PRIu64 " R %04x\n", m.cycle, address);
    return (uint8_t)((address * 31 + 7) ^ (address >> 8));
}

static void trace_write(rl_nes_cart *c, uint16_t address, uint8_t value)
{
    (void)c;
    printf("%" PRIu64 " W %04x %02x\n", m.cycle, address, value);
}

static const rl_nes_cart_ops ops = {.name = "trace", .read_prg = trace_read, .write_prg = trace_write};

int main(int argc, char **argv)
{
    rl_nes_machine_init(&m, argc > 1 && strcmp(argv[1], "--pal") == 0 ? RL_NES_PAL : RL_NES_NTSC);
    for (unsigned i = 0; i < 2048; i++)
        m.wram[i] = (uint8_t)((i * 31 + 7) ^ (i >> 8));
    static rl_nes_cart cart;
    cart.ops = &ops;
    m.cart = &cart;
    char line[128];
    while (fgets(line, sizeof line, stdin)) {
        char kind[8];
        unsigned a = 0, v = 0;
        if (sscanf(line, "%7s %x %x", kind, &a, &v) < 1)
            continue;
        uint64_t start = m.cycle;
        if (kind[0] == 'r')
            rl_nes_machine_read(&m, (uint16_t)a);
        else if (kind[0] == 'w')
            rl_nes_machine_write(&m, (uint16_t)a, (uint8_t)v);
        else
            break;
        printf("O %" PRIu64 "\n", m.cycle - start);
    }
    return 0;
}

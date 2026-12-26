/**
 * @file mapper_script.c
 * @brief Runs a cartridge board script on the device and prints each event, for the comparison
 * with ares (check/oracle/ares/mapper-compare.py).
 *
 * The first line is "cfg <mapper> <submapper> <prg rom> <chr rom> <chr ram> <prg ram> <mirror 0
 * horizontal 1 vertical> <seed>"; the sizes are bytes. Then one event per line, cycles are CPU
 * cycles since power: "<cycle> w <addr> <byte>" (CPU write), "<cycle> r <addr>" (CPU read; the data
 * bus holds the last value read or written), "<cycle> a <addr>" (the PPU puts addr on its address
 * bus), "<cycle> pr <addr>" and "<cycle> pw <addr> <byte>" (PPU read and write of 0x0000 to
 * 0x3FFF) and "<cycle> end". Each event prints "E <cycle> <kind> <value> <irq> <8 PRG offsets>
 * <16 CHR offsets> <4 nametable pages>": the offset of the first and last byte of each 8 KiB CPU
 * window and each 1 KiB PPU window, found through six copies of the board whose PRG or CHR
 * memory holds its own offset, and "I <cycle> <level>" whenever the IRQ output changes.
 */
#include "boards.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define INSTANCES 7

typedef struct instance {
    uint8_t *prg, *chr, *chr_ram_init;
    rl_nes_cart *cart;
} instance;

static instance inst[INSTANCES];
static rl_nes_ppu fake_ppu;
static uint32_t rng_state;

static uint8_t rng(void)
{
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 17;
    rng_state ^= rng_state << 5;
    return (uint8_t)(rng_state >> 11);
}

typedef struct config {
    unsigned mapper, submapper, prg, chr_rom, chr_ram, prg_ram, mirror, seed;
} config;

static bool build(const config *c, unsigned mode, instance *in)
{
    bool encode_prg = mode >= 4, encode_chr = mode >= 1 && mode <= 3;
    unsigned shift = 8 * (encode_prg ? mode - 4 : encode_chr ? mode - 1 : 0);
    rng_state = c->seed * 2654435761u + 12345u;
    in->prg = malloc(c->prg);
    for (unsigned i = 0; i < c->prg; i++)
        in->prg[i] = encode_prg ? (uint8_t)(i >> shift) : rng();
    in->chr = malloc(c->chr_rom ? c->chr_rom : 1);
    for (unsigned i = 0; i < c->chr_rom; i++)
        in->chr[i] = encode_chr ? (uint8_t)(i >> shift) : rng();
    rl_nes_cart_desc d = {.mapper = c->mapper, .submapper = c->submapper, .prg_rom = in->prg, .prg_rom_size = c->prg,
                          .chr_rom = c->chr_rom ? in->chr : NULL, .chr_rom_size = c->chr_rom,
                          .prg_ram_size = c->prg_ram, .chr_ram_size = c->chr_ram,
                          .mirroring = c->mirror ? RL_NES_CART_MIRROR_VERTICAL : RL_NES_CART_MIRROR_HORIZONTAL};
    in->cart = rl_nes_cart_create(&d);
    if (!in->cart)
        return false;
    if (encode_chr)
        for (unsigned i = 0; i < c->chr_ram; i++)
            in->cart->chr_ram[i] = (uint8_t)(i >> shift);
    in->cart->ppu = &fake_ppu;
    rl_nes_cart_power(in->cart);
    return true;
}

static uint32_t decode_prg(uint32_t address)
{
    uint32_t v = 0;
    for (unsigned k = 0; k < 3; k++)
        v |= (uint32_t)inst[4 + k].cart->ops->read_prg(inst[4 + k].cart, (uint16_t)address, 0) << (8 * k);
    return v;
}

static uint32_t decode_chr(uint32_t address)
{
    uint32_t v = 0;
    for (unsigned k = 0; k < 3; k++)
        v |= (uint32_t)inst[1 + k].cart->ops->read_chr(inst[1 + k].cart, (uint16_t)address) << (8 * k);
    return v;
}

static uint64_t cycles;
static uint8_t bus;
static bool last_irq;

static bool irq_of(const rl_nes_cart *c) { return c->ops->irq && c->ops->irq(c); }

static void until(uint64_t t)
{
    while (cycles < t) {
        cycles++;
        for (unsigned k = 0; k < INSTANCES; k++)
            if (inst[k].cart->ops->run_to)
                inst[k].cart->ops->run_to(inst[k].cart, cycles);
        bool irq = irq_of(inst[0].cart);
        if (irq != last_irq) {
            last_irq = irq;
            printf("I %" PRIu64 " %u\n", cycles, irq ? 1u : 0u);
        }
    }
}

static void report(uint64_t t, const char *kind, int value, bool has_chr)
{
    rl_nes_cart *c0 = inst[0].cart;
    printf("E %" PRIu64 " %s %d %u", t, kind, value, irq_of(c0) ? 1u : 0u);
    for (unsigned w = 0; w < 4; w++) {
        uint32_t a = 0x8000 + w * 0x2000;
        printf(" %x %x", decode_prg(a), decode_prg(a + 0x1fff));
    }
    for (unsigned w = 0; w < 8; w++) {
        if (!has_chr) {
            printf(" - -");
            continue;
        }
        uint32_t a = w * 0x400;
        printf(" %x %x", decode_chr(a), decode_chr(a + 0x3ff));
    }
    for (unsigned nt = 0; nt < 4; nt++)
        printf(" %d", c0->ops->nametable ? c0->ops->nametable(c0, nt) : (int)((nt >> 1) & 1));
    printf("\n");
}

int main(void)
{
    static char line[256];
    config cfg = {0};
    bool configured = false;
    fake_ppu.cpu_divider = 12;
    fake_ppu.ppu_divider = 4;
    while (fgets(line, sizeof line, stdin)) {
        if (!strncmp(line, "cfg ", 4)) {
            if (sscanf(line + 4, "%u %u %u %u %u %u %u %u", &cfg.mapper, &cfg.submapper, &cfg.prg, &cfg.chr_rom,
                       &cfg.chr_ram, &cfg.prg_ram, &cfg.mirror, &cfg.seed) < 8)
                return 2;
            for (unsigned k = 0; k < INSTANCES; k++)
                if (!build(&cfg, k, &inst[k]))
                    return 2;
            configured = true;
            continue;
        }
        if (!configured)
            continue;
        unsigned long long t;
        char kind[8];
        unsigned a = 0, v = 0;
        if (sscanf(line, "%llu %7s %x %x", &t, kind, &a, &v) < 2)
            continue;
        until(t);
        int value = -1;
        rl_nes_cart *c0 = inst[0].cart;
        if (!strcmp(kind, "w")) {
            for (unsigned k = 0; k < INSTANCES; k++)
                inst[k].cart->cycle = t;
            for (unsigned k = 0; k < INSTANCES; k++)
                if (inst[k].cart->ops->write_prg)
                    inst[k].cart->ops->write_prg(inst[k].cart, (uint16_t)a, (uint8_t)v);
            bus = (uint8_t)v;
        } else if (!strcmp(kind, "r")) {
            value = c0->ops->read_prg(c0, (uint16_t)a, bus);
            bus = (uint8_t)value;
        } else if (!strcmp(kind, "a")) {
            fake_ppu.dots = (uint64_t)t * 3u;
            for (unsigned k = 0; k < INSTANCES; k++)
                if (inst[k].cart->ops->address_bus)
                    inst[k].cart->ops->address_bus(inst[k].cart, (uint16_t)(a & 0x3fff));
        } else if (!strcmp(kind, "pr")) {
            value = c0->ops->read_chr ? c0->ops->read_chr(c0, (uint16_t)a) : 0xa5;
        } else if (!strcmp(kind, "pw")) {
            for (unsigned k = 0; k < INSTANCES; k++)
                if (inst[k].cart->ops->write_chr)
                    inst[k].cart->ops->write_chr(inst[k].cart, (uint16_t)a, (uint8_t)v);
        } else if (!strcmp(kind, "end")) {
            break;
        } else {
            continue;
        }
        report(t, kind, value, cfg.chr_rom || cfg.chr_ram);
    }
    return 0;
}

/**
 * @file ppu_script.c
 * @brief Runs a PPU script on the device and prints each CPU cycle, for the
 * comparison with ares (check/oracle/ares/ppu-compare.py).
 *
 * The script has one event per line: "c <addr> <hex bytes>" (cartridge CHR RAM),
 * "<cycle> w <addr> <byte>" (register write), "<cycle> r <addr>" (register read),
 * "<cycle> o <byte>" (OAM DMA byte), "<cycle> m <mode>" (nametable mirroring: 0
 * horizontal, 1 vertical, 2 single low, 3 single high) or "<cycle> end". The CPU open
 * bus is the last value written or read. Usage: ppu_script [--pal|--dendy] [--dump N]
 * Each CPU cycle prints "<nmi> <A12 rises>", each read "R <register> <value> <nmi>" and
 * each frame "F <number> <hash>"; with --dump N the pixels of frame N follow its line.
 */
#include "ppu.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static rl_nes_ppu dev;
static uint8_t chr[8192];
static uint32_t a12_rises;
static bool a12_last;
static int dump_frame = -1;

static uint8_t cart_read(void *ctx, uint16_t address)
{
    (void)ctx;
    return chr[address & 0x1fff];
}

static void cart_write(void *ctx, uint16_t address, uint8_t value)
{
    (void)ctx;
    chr[address & 0x1fff] = value;
}

static void cart_bus(void *ctx, uint16_t address)
{
    (void)ctx;
    bool a12 = (address & 0x1000) != 0;
    if (a12 && !a12_last)
        a12_rises++;
    a12_last = a12;
}

static void on_frame(void *ctx, const uint16_t *pixels)
{
    (void)ctx;
    uint64_t h = 1469598103934665603ull;
    for (unsigned i = 0; i < 256 * 240; i++) {
        uint32_t v = pixels[i] & 0x1ff;
        h = (h ^ (v & 0xff)) * 1099511628211ull;
        h = (h ^ (v >> 8)) * 1099511628211ull;
    }
    printf("F %" PRIu64 " %016" PRIx64 "\n", dev.frames, h);
    if (dump_frame >= 0 && (uint64_t)dump_frame == dev.frames) {
        for (unsigned y = 0; y < 240; y++) {
            printf("Y %u", y);
            for (unsigned x = 0; x < 256; x++)
                printf(" %x", pixels[y * 256 + x] & 0x1ffu);
            printf("\n");
        }
    }
}

static uint64_t cycles;
static uint8_t bus;

static void until(uint64_t t)
{
    while (cycles < t) {
        cycles++;
        rl_nes_ppu_run_to(&dev, cycles);
        printf("%u %u\n", rl_nes_ppu_nmi_line(&dev) ? 1u : 0u, a12_rises);
        a12_rises = 0;
    }
}

int main(int argc, char **argv)
{
    rl_nes_ppu_region region = RL_NES_PPU_NTSC;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--pal") == 0)
            region = RL_NES_PPU_PAL;
        else if (strcmp(argv[i], "--dendy") == 0)
            region = RL_NES_PPU_DENDY;
        else if (strcmp(argv[i], "--dump") == 0 && i + 1 < argc)
            dump_frame = atoi(argv[i + 1]);
    }
    rl_nes_ppu_cart cart = {NULL, cart_read, cart_write, NULL, cart_bus};
    rl_nes_ppu_set_cart(&dev, &cart);
    rl_nes_ppu_init(&dev, region);
    rl_nes_ppu_set_frame_sink(&dev, on_frame, NULL);
    static char line[40000];
    while (fgets(line, sizeof line, stdin)) {
        if (line[0] == 'c') {
            unsigned a = 0;
            int n = 0;
            if (sscanf(line + 1, "%x %n", &a, &n) < 1)
                continue;
            const char *p = line + 1 + n;
            unsigned v;
            int k;
            while (sscanf(p, "%2x%n", &v, &k) == 1) {
                chr[a++ & 0x1fff] = (uint8_t)v;
                p += k;
            }
            continue;
        }
        unsigned long long t;
        char kind[8];
        unsigned a = 0, v = 0;
        if (sscanf(line, "%llu %7s %x %x", &t, kind, &a, &v) < 2)
            continue;
        until(t);
        rl_nes_ppu_run_to(&dev, t);
        if (kind[0] == 'w') {
            rl_nes_ppu_write(&dev, (uint16_t)a, (uint8_t)v, bus, t);
            bus = (uint8_t)v;
        } else if (kind[0] == 'r') {
            uint8_t d = rl_nes_ppu_read(&dev, (uint16_t)a, t);
            bus = d;
            printf("R %x %u %u\n", a & 7, d, rl_nes_ppu_nmi_line(&dev) ? 1u : 0u);
        } else if (kind[0] == 'o') {
            rl_nes_ppu_oam_dma_write(&dev, (uint8_t)a, t);
            bus = (uint8_t)a;
        } else if (kind[0] == 'm') {
            rl_nes_ppu_set_mirroring(&dev, (rl_nes_ppu_mirroring)a);
        }
    }
    return 0;
}

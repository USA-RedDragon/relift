/**
 * @file test_n64.c
 * @brief The Nintendo 64 machine: the memory map, MI, PI DMA and its
 * timing, SP DMA, VI's line counter and interrupt, the scan-out, the CPU's
 * read latency and the high-level boot. ROMs are synthetic.
 */
#include "runner.h"

#include "n64.h"
#include "n64_int.h"

#include <stdlib.h>
#include <string.h>

/** @brief Whether the n guest bytes of RDRAM at a equal b. */
static bool ram_eq(rl_n64 *m, uint32_t a, const uint8_t *b, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) {
        uint8_t v;
        rl_n64_rdram_get(m, a + i, &v, 1);
        if (v != b[i])
            return false;
    }
    return true;
}

typedef struct mach {
    rl_sched *s;
    rl_sched_cpu *k;
    rl_n64 *m;
    uint8_t *rom;
} mach;

static mach mach_new_region(size_t rom_len, uint8_t region)
{
    mach t;
    t.rom = calloc(1, rom_len);
    for (size_t i = 0; i < rom_len; i++)
        t.rom[i] = (uint8_t)(i * 7u + (i >> 8));
    t.rom[0] = 0x80;
    t.rom[1] = 0x37;
    t.rom[2] = 0x12;
    t.rom[3] = 0x40;
    t.rom[0x3E] = region;
    t.s = rl_sched_create(NULL);
    t.k = rl_sched_add_cpu(t.s, 1);
    t.m = rl_n64_create(t.rom, rom_len);
    rl_n64_attach(t.m, t.s, t.k);
    rl_n64_mi_lower(t.m, RL_N64_IRQ_ALL);
    return t;
}

static mach mach_new(size_t rom_len)
{
    return mach_new_region(rom_len, (uint8_t)(0x3Eu * 7u));
}

static void mach_free(mach *t)
{
    rl_n64_destroy(t->m);
    rl_sched_destroy(t->s);
    free(t->rom);
}

/** @brief Moves the CPU on by n cycles and runs the events due. */
static void advance(mach *t, uint64_t n)
{
    rl_sched_stall(t->k, n);
    rl_sched_run(t->k);
}


TEST(n64_a_field_shows_at_4_3_with_its_lines_doubled)
{
    uint8_t rom[0x40] = {0x80, 0x37, 0x12, 0x40};
    rl_n64 *m = rl_n64_create(rom, sizeof rom);
    uint32_t w, h;
    rl_n64_write(m, 0x04400018u, 4, 0x20Du);
    rl_n64_write(m, 0x04400000u, 4, 0x3002u);
    rl_n64_scanout_shown(m, 640, 240, &w, &h);
    CHECK_EQ(w, 640u);
    CHECK_EQ(h, 480u);
    rl_n64_write(m, 0x04400018u, 4, 0x271u);
    rl_n64_write(m, 0x04400000u, 4, 0x3042u);
    rl_n64_scanout_shown(m, 640, 576, &w, &h);
    CHECK_EQ(w, 768u);
    CHECK_EQ(h, 576u);
    rl_n64_destroy(m);
}

TEST(n64_every_mi_interrupt_is_up_at_power_on)
{
    uint8_t rom[0x40] = {0x80, 0x37, 0x12, 0x40};
    rl_n64 *m = rl_n64_create(rom, sizeof rom);
    CHECK_EQ(rl_n64_read(m, 0x04300008u, 4), RL_N64_IRQ_ALL);
    CHECK_EQ(rl_n64_irq_pending(m), 0);
    rl_n64_write(m, 0x0430000Cu, 4, 0x0080u);
    CHECK_EQ(rl_n64_irq_pending(m), RL_N64_IRQ_VI);
    rl_n64_write(m, 0x04400010u, 4, 0);
    CHECK_EQ(rl_n64_irq_pending(m), 0);
    rl_n64_destroy(m);
}

TEST(n64_rdram_registers_select_individual_chips_and_broadcast_writes)
{
    mach t = mach_new(0x102000);
    rl_n64_boot_info b = {.cic = 6102, .entry = 0x80000400u};
    rl_n64_boot(t.m, &b);
    uint32_t base = 0x03F00000u;
    CHECK_EQ(rl_n64_read(t.m, base + 0x24, 4), 0);
    rl_n64_write(t.m, 0x04300000u, 4, 0x2000u);
    for (unsigned i = 0; i < 4; i++) {
        uint32_t a = base + i * 0x800u;
        CHECK_EQ(rl_n64_read(t.m, a, 4), 0xb4190010u);
        CHECK_EQ(rl_n64_read(t.m, a + 4, 4), i << 27);
        CHECK_EQ(rl_n64_read(t.m, a + 0x24, 4), 0x500u);
        rl_n64_write(t.m, a, 4, 0);
        rl_n64_write(t.m, a + 0x24, 4, 0);
        CHECK_EQ(rl_n64_read(t.m, a, 4), 0xb4190010u);
        CHECK_EQ(rl_n64_read(t.m, a + 0x24, 4), 0x500u);
    }
    for (unsigned off = 0x10; off <= 0x20; off += 4) {
        const uint32_t broadcast = off == 0x14 ? 0x0200 : off == 0x1C ? 0x0040C0E0 : 0x1234;
        const uint32_t selected = off == 0x14 ? 0x0300 : off == 0x1C ? 0x0040C0E0 : 0xABCD;
        rl_n64_write(t.m, base + 0x80000 + off, 4, 0x1234);
        CHECK_EQ(rl_n64_read(t.m, base + 0x80000 + off, 4), 0);
        rl_n64_write(t.m, base + 0x800 + off, 4, 0xabcd);
        CHECK_EQ(rl_n64_read(t.m, base + off, 4), broadcast);
        CHECK_EQ(rl_n64_read(t.m, base + 0xc00 + off, 4), selected);
        CHECK_EQ(rl_n64_read(t.m, base + 0x1800 + off, 4), broadcast);
    }
    rl_n64_write(t.m, base + 8, 4, 0x20);
    CHECK_EQ(rl_n64_read(t.m, base + 8, 4), 0x03030223);
    rl_n64_write(t.m, base + 8, 4, 8);
    CHECK_EQ(rl_n64_read(t.m, base + 8, 4), 0x03030223);
    rl_n64_write(t.m, 0x04300000u, 4, 0x10f);
    rl_n64_write(t.m, base + 8, 4, 8u << 16);
    CHECK_EQ(rl_n64_read(t.m, base + 8, 4), 0x0303020b);
    CHECK_EQ(rl_n64_read(t.m, 0x04300000u, 4), 0x20f);
    rl_n64_write(t.m, base + 12, 4, 0x82000000u);
    CHECK_EQ(rl_n64_read(t.m, base + 12, 4), 0x42c0c0c0u);
    CHECK_EQ(rl_n64_read(t.m, 0x04700008u, 4), 0x1e);
    rl_n64_write(t.m, base + 4, 4, 8u << 26);
    CHECK_EQ(rl_n64_read(t.m, base, 4), 0);
    CHECK_EQ(rl_n64_read(t.m, base + 0x2004, 4), 8u << 26);
    rl_n64_write(t.m, 0x0470000cu, 4, 0);
    CHECK_EQ(rl_n64_read(t.m, base + 0x2000, 4), 0);
    rl_n64_write(t.m, 0x0470000cu, 4, 0x14);
    CHECK_EQ(rl_n64_read(t.m, base + 0x2000, 4), 0xb4190010u);
    mach_free(&t);
}

TEST(n64_rdram_device_id_masks_unwired_bits)
{
    mach t = mach_new(0x2000);
    rl_n64_boot_info b = {.cic = 6102, .entry = 0x80000400u};
    rl_n64_boot(t.m, &b);
    rl_n64_write(t.m, 0x04300000u, 4, 0x2000u);
    const uint32_t reg = 0x03F00004u;
    rl_n64_write(t.m, reg, 4, 0x037F007Fu);
    CHECK_EQ(rl_n64_read(t.m, reg, 4), 0);
    rl_n64_write(t.m, reg, 4, 0x237F007Fu);
    CHECK_EQ(rl_n64_read(t.m, reg + 0x2000u, 4), 0x20000000u);
    CHECK_EQ(rl_n64_read(t.m, reg + 0x800u, 4), 0x08000000u);
    mach_free(&t);
}

TEST(n64_rdram_mode_masks_fixed_zero_bits)
{
    mach t = mach_new(0x2000);
    rl_n64_boot_info b = {.cic = 6102, .entry = 0x80000400u};
    rl_n64_boot(t.m, &b);
    rl_n64_write(t.m, 0x04300000u, 4, 0x2000u);
    const uint32_t mode = 0x03F0000Cu;
    rl_n64_write(t.m, mode, 4, 0x52373F3Fu);
    CHECK_EQ(rl_n64_read(t.m, mode, 4) & 0x10373F3Fu, 0);
    rl_n64_write(t.m, mode, 4, 0x42C8C0C0u);
    CHECK_EQ(rl_n64_read(t.m, mode, 4) & 0x0F08C0C0u, 0x02080000u);
    mach_free(&t);
}

TEST(n64_ri_mode_masks_unused_bits)
{
    mach t = mach_new(0x2000);
    rl_n64_boot_info b = {.cic = 6102, .entry = 0x80000400u};
    rl_n64_boot(t.m, &b);
    const uint32_t mode = 0x04700000u;
    CHECK_EQ(rl_n64_read(t.m, mode, 4), 0x0Eu);
    rl_n64_write(t.m, mode, 4, 0xFFFFFFF5u);
    CHECK_EQ(rl_n64_read(t.m, mode, 4), 5u);
    rl_n64_write(t.m, mode, 4, 0xFFFFFFFAu);
    CHECK_EQ(rl_n64_read(t.m, mode, 4), 10u);
    mach_free(&t);
}

TEST(n64_rdram_refrow_fields_are_per_chip)
{
    mach t = mach_new(0x2000);
    rl_n64_boot_info b = {.cic = 6102, .entry = 0x80000400u};
    rl_n64_boot(t.m, &b);
    rl_n64_write(t.m, 0x04300000u, 4, 0x2000u);
    const uint32_t ref = 0x03F00014u, next = ref + 0x800u, broadcast = ref + 0x80000u;
    rl_n64_write(t.m, broadcast, 4, 0xAA55FFAAu);
    CHECK_EQ(rl_n64_read(t.m, broadcast, 4), 0);
    CHECK_EQ(rl_n64_read(t.m, ref, 4), 0xAA000300u);
    CHECK_EQ(rl_n64_read(t.m, next, 4), 0xAA000300u);
    rl_n64_write(t.m, next, 4, 0x550802FFu);
    CHECK_EQ(rl_n64_read(t.m, ref, 4), 0xAA000300u);
    CHECK_EQ(rl_n64_read(t.m, next, 4), 0x54080200u);
    mach_free(&t);
}

TEST(n64_rdram_specfunc_does_not_replace_minimum_intervals)
{
    mach t = mach_new(0x2000);
    rl_n64_boot_info b = {.cic = 6102, .entry = 0x80000400u};
    rl_n64_boot(t.m, &b);
    rl_n64_write(t.m, 0x04300000u, 4, 0x2000u);
    const uint32_t min = 0x03F0001Cu, next = min + 0x800u, broadcast = min + 0x80000u;
    const uint64_t chip0 = rl_n64_read(t.m, min, 4), chip1 = rl_n64_read(t.m, next, 4);
    CHECK_EQ(chip0, 0x0040C0E0u);
    CHECK_EQ(chip1, 0x0040C0E0u);
    rl_n64_write(t.m, min, 4, 0xE0E0E0E0u);
    CHECK_EQ(rl_n64_read(t.m, min, 4), chip0);
    rl_n64_write(t.m, broadcast, 4, 1);
    CHECK_EQ(rl_n64_read(t.m, min, 4), chip0);
    CHECK_EQ(rl_n64_read(t.m, next, 4), chip1);
    CHECK_EQ(rl_n64_read(t.m, broadcast, 4), 0);
    mach_free(&t);
}

TEST(n64_ri_select_option_z_reads_and_writes_the_selected_rdram_chip)
{
    mach t = mach_new(0x2000);
    rl_n64_boot_info boot = {.cic = 6102, .entry = 0x80000400u};
    rl_n64_boot(t.m, &boot);
    const uint32_t select = 0x0470000Cu, chip0 = 0x03F00010u, chip1 = chip0 + 0x800u;
    rl_n64_write(t.m, chip0, 4, 0x1234u);
    rl_n64_write(t.m, chip1, 4, 0x5678u);
    CHECK_EQ(rl_n64_read(t.m, chip0, 4), 0x1234u);
    CHECK_EQ(rl_n64_read(t.m, chip1, 4), 0x5678u);
    rl_n64_write(t.m, select, 4, 0x28u);
    CHECK_EQ(rl_n64_read(t.m, select, 4), 0x28u);
    CHECK_EQ(rl_n64_read(t.m, chip0, 4), 0x1234u);
    rl_n64_write(t.m, chip1, 4, 0x9ABCu);
    CHECK_EQ(rl_n64_read(t.m, chip1, 4), 0x9ABCu);
    CHECK_EQ(rl_n64_read(t.m, chip0, 4), 0x1234u);
    rl_n64_write(t.m, select, 4, 0);
    rl_n64_write(t.m, chip1, 4, 0xDEF0u);
    CHECK_EQ(rl_n64_read(t.m, chip1, 4), 0);
    rl_n64_write(t.m, select, 4, 0x14u);
    CHECK_EQ(rl_n64_read(t.m, chip1, 4), 0x9ABCu);
    mach_free(&t);
}

TEST(n64_ri_overrange_is_sticky_and_peek_has_no_side_effect)
{
    mach t = mach_new(0x2000);
    const uint32_t error = 0x04700018u, load = 0x04700008u;
    uint64_t peek = UINT64_MAX;
    CHECK_EQ(rl_n64_read(t.m, error, 4), 0);
    bool mapped = rl_n64_peek(t.m, 0x00800000u, 4, &peek);
    CHECK_EQ(rl_n64_read(t.m, error, 4), 0);
    CHECK_EQ(rl_n64_read(t.m, 0x00800000u, 4), 0);
    CHECK_EQ(rl_n64_read(t.m, error, 4), 4);
    CHECK(mapped);
    CHECK_EQ(peek, 0);
    CHECK_EQ(rl_n64_read(t.m, load, 4) & 1u, 0);
    rl_n64_write(t.m, error, 4, 0);
    CHECK_EQ(rl_n64_read(t.m, error, 4), 0);
    rl_n64_write(t.m, 0x03EFFFFCu, 4, 0x12345678u);
    CHECK_EQ(rl_n64_read(t.m, error, 4), 4);
    rl_n64_write(t.m, error, 4, UINT32_MAX);
    CHECK_EQ(rl_n64_read(t.m, error, 4), 0);
    (void)rl_n64_read(t.m, 0x03F00000u, 4);
    CHECK_EQ(rl_n64_read(t.m, error, 4), 0);
    mach_free(&t);
}

TEST(n64_ri_bank_status_write_sets_dirty_and_clears_valid)
{
    mach t = mach_new(0x2000);
    const uint32_t bank = 0x0470001Cu;
    rl_n64_write(t.m, bank, 4, 0x1234);
    CHECK_EQ(rl_n64_read(t.m, bank, 4), 0xFF00u);
    mach_free(&t);
}

TEST(n64_mi_mode_preserves_each_flag_when_set_and_clear_are_written_together)
{
    mach t = mach_new(0x2000);
    const uint32_t mode = 0x04300000u;
    static const uint32_t clear[] = {0x80u, 0x200u, 0x1000u};
    static const uint32_t bits[] = {0x80u, 0x100u, 0x200u};
    for (unsigned i = 0; i < 3; ++i) {
        uint32_t set = clear[i] << 1;
        rl_n64_write(t.m, mode, 4, clear[i]);
        rl_n64_write(t.m, mode, 4, clear[i] | set | 0x25u);
        CHECK_EQ(rl_n64_read(t.m, mode, 4) & (bits[i] | 0x7Fu), 0x25u);
        rl_n64_write(t.m, mode, 4, set);
        rl_n64_write(t.m, mode, 4, clear[i] | set | 0x52u);
        CHECK_EQ(rl_n64_read(t.m, mode, 4) & (bits[i] | 0x7Fu), bits[i] | 0x52u);
        rl_n64_write(t.m, mode, 4, clear[i]);
    }
    mach_free(&t);
}

TEST(n64_mi_mask_and_version)
{
    mach t = mach_new(0x2000);
    CHECK_EQ(rl_n64_read(t.m, 0x04300004u, 4), 0x02020102u);
    rl_n64_write(t.m, 0x0430000Cu, 4, 0x0AAAu);
    CHECK_EQ(rl_n64_read(t.m, 0x0430000Cu, 4), 0x3Fu);
    rl_n64_write(t.m, 0x0430000Cu, 4, 0x0001u | 0x0004u);
    CHECK_EQ(rl_n64_read(t.m, 0x0430000Cu, 4), 0x3Cu);
    CHECK_EQ(rl_n64_irq_pending(t.m), 0);
    mach_free(&t);
}

TEST(n64_reads_wait_for_the_rcp_and_the_pi_bus)
{
    mach t = mach_new(0x2000);
    CHECK_EQ(rl_n64_read_stall(t.m, 0x00100000u), 0);
    CHECK_EQ(rl_n64_read_stall(t.m, 0xA4400010u), 20);
    CHECK_EQ(rl_n64_read_stall(t.m, 0x04001000u), 20);
    CHECK_EQ(rl_n64_read_stall(t.m, 0x1FC007FCu), 20);
    CHECK_EQ(rl_n64_read_stall(t.m, 0x10000000u), 270);
    rl_n64_write(t.m, 0x08000000u, 4, 0x12345678u);
    CHECK_EQ(rl_n64_read_stall(t.m, 0x10000000u), 20 + 2 * 200);
    advance(&t, 150);
    CHECK_EQ(rl_n64_read_stall(t.m, 0x10000000u), 20 + 2 * 50);
    advance(&t, 100);
    CHECK_EQ(rl_n64_read_stall(t.m, 0x10000000u), 270);
    mach_free(&t);
}

TEST(n64_rdram_is_big_endian_and_narrow_register_reads_take_their_bytes)
{
    mach t = mach_new(0x2000);
    rl_n64_write(t.m, 0x100u, 4, 0x11223344u);
    CHECK_EQ(rl_n64_rdram(t.m)[(0x100) ^ 3], 0x11);
    CHECK_EQ(rl_n64_read(t.m, 0x102u, 2), 0x3344u);
    CHECK_EQ(rl_n64_read(t.m, 0x04300004u, 1), 0x02u);
    CHECK_EQ(rl_n64_read(t.m, 0x04300007u, 1), 0x02u);
    CHECK_EQ(rl_n64_read(t.m, 0x04300006u, 2), 0x0102u);
    CHECK_EQ(rl_n64_read(t.m, 0x10000000u, 4), 0x80371240u);
    mach_free(&t);
}

TEST(n64_pi_dma_copies_the_cartridge_and_raises_its_interrupt_later)
{
    mach t = mach_new(0x10000);
    rl_n64_write(t.m, 0x04600014u, 4, 0x40);
    rl_n64_write(t.m, 0x04600018u, 4, 0x12);
    rl_n64_write(t.m, 0x0460001Cu, 4, 0x07);
    rl_n64_write(t.m, 0x04600020u, 4, 0x03);
    rl_n64_write(t.m, 0x0430000Cu, 4, 0x200u);
    rl_n64_write(t.m, 0x04600000u, 4, 0x2000u);
    rl_n64_write(t.m, 0x04600004u, 4, 0x10001000u);
    rl_n64_write(t.m, 0x0460000Cu, 4, 0xFFFu);
    CHECK(ram_eq(t.m, 0x2000, t.rom + 0x1000, 0x1000));
    CHECK_EQ(rl_n64_read(t.m, 0x04600010u, 4) & 1u, 1u);
    CHECK_EQ(rl_n64_read(t.m, 0x04600000u, 4), 0x3000u);
    CHECK_EQ(rl_n64_read(t.m, 0x04600004u, 4), 0x10002000u);
    uint32_t pages = 0x1000u / 0x200u;
    uint32_t cycles = ((14u + 0x40u + 1u) * pages + (0x12u + 1u + 0x03u + 1u) * 0x1000u / 2u + 26u * 28u) * 3u / 2u;
    advance(&t, cycles - 1u);
    CHECK_EQ(rl_n64_irq_pending(t.m), 0);
    advance(&t, 2);
    CHECK_EQ(rl_n64_read(t.m, 0x04600010u, 4), 0x8u);
    CHECK_EQ(rl_n64_irq_pending(t.m), RL_N64_IRQ_PI);
    rl_n64_write(t.m, 0x04600010u, 4, 2u);
    CHECK_EQ(rl_n64_irq_pending(t.m), 0);
    CHECK_EQ(rl_n64_get_stats(t.m)->pi_dmas, 1);
    mach_free(&t);
}

TEST(n64_pi_registers_are_ignored_while_busy)
{
    mach t = mach_new(0x10000);
    rl_n64_write(t.m, 0x04600000u, 4, 0x2000u);
    rl_n64_write(t.m, 0x04600004u, 4, 0x10001000u);
    rl_n64_write(t.m, 0x0460000Cu, 4, 0x7Fu);
    rl_n64_write(t.m, 0x04600000u, 4, 0x4000u);
    CHECK_EQ(rl_n64_read(t.m, 0x04600000u, 4), 0x2080u);
    CHECK_EQ(rl_n64_read(t.m, 0x04600010u, 4), 0x5u);
    rl_n64_write(t.m, 0x04600010u, 4, 1u);
    CHECK_EQ(rl_n64_read(t.m, 0x04600010u, 4), 0u);
    mach_free(&t);
}

TEST(n64_sp_dma_moves_rows_between_rdram_and_dmem)
{
    mach t = mach_new(0x2000);
    for (unsigned i = 0; i < 64; i++)
        rl_n64_rdram(t.m)[(0x8000 + i) ^ 3] = (uint8_t)i;
    rl_n64_write(t.m, 0x04040000u, 4, 0x0100u);
    rl_n64_write(t.m, 0x04040004u, 4, 0x8000u);
    rl_n64_write(t.m, 0x04040008u, 4, (8u << 20) | (1u << 12) | 15u);
    CHECK_EQ(rl_n64_read(t.m, 0x04040018u, 4), 1u);
    CHECK_EQ(rl_n64_spmem(t.m)[0x101], 0);
    advance(&t, 64);
    CHECK_EQ(rl_n64_read(t.m, 0x04040018u, 4), 0u);
    CHECK_EQ(rl_n64_read(t.m, 0x04040008u, 4), 0x800FF8u);
    CHECK_EQ(rl_n64_spmem(t.m)[0x100], 0);
    CHECK_EQ(rl_n64_spmem(t.m)[0x10F], 15);
    CHECK_EQ(rl_n64_spmem(t.m)[0x110], 24);
    CHECK_EQ(rl_n64_read(t.m, 0x04000110u, 4), 0x18191A1Bu);
    CHECK_EQ(rl_n64_read(t.m, 0x0404001Cu, 4), 0);
    CHECK_EQ(rl_n64_read(t.m, 0x0404001Cu, 4), 1);
    rl_n64_write(t.m, 0x0404001Cu, 4, 0);
    CHECK_EQ(rl_n64_read(t.m, 0x0404001Cu, 4), 0);
    CHECK_EQ(rl_n64_read(t.m, 0x04040010u, 4) & 1u, 1u);
    mach_free(&t);
}

/** @brief The NTSC progressive setup krom's tests write. */
static uint64_t step_run(void *user, uint32_t *pc, uint64_t from, uint64_t to, bool step, bool discard)
{
    (void)step;
    (void)discard;
    rl_n64 *m = user;
    m->spmem[0] = (uint8_t)rl_n64_rsp_mfc0(m, 7, from);
    rl_n64_rsp_mtc0(m, 4, 0x400u, from);
    *pc = (*pc + 4u) & 0xFFCu;
    return to;
}

TEST(n64_rsp_single_step_halts_without_break_or_cop0_side_effects)
{
    static const rl_n64_rsp_ops ops = {.run = step_run};
    mach t = mach_new(0x2000);
    rl_n64_set_rsp(t.m, &ops, t.m);
    rl_n64_write(t.m, 0x04080000u, 4, 0x28);
    rl_n64_write(t.m, 0x04040010u, 4, 0x145);
    advance(&t, 12);
    CHECK_EQ(rl_n64_read(t.m, 0x04040010u, 4), 0x61u);
    CHECK_EQ(rl_n64_read(t.m, 0x04080000u, 4), 0x2Cu);
    CHECK_EQ(rl_n64_read(t.m, 0x0404001Cu, 4), 0u);
    CHECK_EQ(rl_n64_read(t.m, 0x04300008u, 4) & 1u, 0u);
    CHECK_EQ(t.m->spmem[0], 11u);
    rl_n64_write(t.m, 0x04040010u, 4, 0x21);
    advance(&t, 12);
    CHECK_EQ(rl_n64_read(t.m, 0x04040010u, 4), 0xC0u);
    CHECK_EQ(t.m->spmem[0], 1u);
    mach_free(&t);
}

typedef struct rdp_seen {
    unsigned commands, words, syncs;
    uint32_t first[2];
} rdp_seen;

static void rdp_command(void *user, const uint32_t *w, unsigned n)
{
    rdp_seen *r = user;
    if (!r->commands++) {
        r->first[0] = w[0];
        r->first[1] = w[1];
    }
    r->words += n;
}

static void rdp_sync(void *user) { ((rdp_seen *)user)->syncs++; }

static void put64(rl_n64 *m, uint32_t a, uint64_t v)
{
    for (int i = 0; i < 8; i++) {
        uint8_t b = (uint8_t)(v >> (56 - 8 * i));
        rl_n64_rdram_put(m, a + (uint32_t)i, &b, 1);
    }
}

TEST(n64_dp_fetches_incrementally_and_drains_before_interrupt)
{
    static const rl_n64_rdp_ops ops = {rdp_command, rdp_sync, NULL, NULL, NULL, NULL};
    mach t = mach_new(0x2000);
    rdp_seen r = {0};
    rl_n64_set_rdp(t.m, &ops, &r);
    put64(t.m, 0x1000, 0x3D10000000000000ull);
    put64(t.m, 0x1008, 0x330000000000F000ull);
    put64(t.m, 0x1010, 0x2900000000000000ull);
    rl_n64_rsp_mtc0(t.m, 8, 0x1000, 0);
    rl_n64_rsp_mtc0(t.m, 9, 0x1010, 0);
    CHECK_EQ(rl_n64_rsp_mfc0(t.m, 10, 0), 0x1000u);
    CHECK_EQ(rl_n64_rsp_mfc0(t.m, 11, 0) & 0x120u, 0x120u);
    advance(&t, 2);
    CHECK_EQ(rl_n64_rsp_mfc0(t.m, 10, 1), 0x1008u);
    rl_n64_rsp_mtc0(t.m, 9, 0x1018, 1);
    advance(&t, 4);
    CHECK_EQ(rl_n64_read(t.m, 0x04100008u, 4), 0x1018u);
    CHECK_EQ(rl_n64_read(t.m, 0x0410000Cu, 4) & 0x170u, 0x70u);
    CHECK_EQ(rl_n64_read(t.m, 0x04100014u, 4), 3u);
    CHECK_EQ(rl_n64_read(t.m, 0x0410001Cu, 4), 1u);
    rl_n64_write(t.m, 0x0410000Cu, 4, 0x140u);
    CHECK_EQ(rl_n64_read(t.m, 0x0410000Cu, 4) & 0x70u, 0x70u);
    CHECK_EQ(rl_n64_rsp_mfc0(t.m, 13, 4), 0u);
    CHECK_EQ(rl_n64_rsp_mfc0(t.m, 15, 4), 0u);
    advance(&t, 5);
    CHECK_EQ(r.syncs, 0u);
    CHECK_EQ(rl_n64_read(t.m, 0x04300008u, 4) & 0x20u, 0u);
    advance(&t, 1);
    CHECK_EQ(r.syncs, 1u);
    CHECK_EQ(rl_n64_read(t.m, 0x04300008u, 4) & 0x20u, 0x20u);
    CHECK_EQ(rl_n64_rsp_mfc0(t.m, 13, 8), 4u);
    CHECK_EQ(rl_n64_rsp_mfc0(t.m, 15, 8), 3u);
    CHECK_EQ(rl_n64_rsp_mfc0(t.m, 14, 8), 8u);
    mach_free(&t);
}

TEST(n64_dp_freezes_buffers_and_flushes_in_flight_dma)
{
    mach t = mach_new(0x2000);
    rl_n64_rsp_mtc0(t.m, 8, 0x1000, 0);
    rl_n64_rsp_mtc0(t.m, 9, 0x1020, 0);
    rl_n64_rsp_mtc0(t.m, 11, 8, 1);
    rl_n64_rsp_mtc0(t.m, 8, 0x2000, 2);
    rl_n64_rsp_mtc0(t.m, 9, 0x2020, 2);
    CHECK_EQ(rl_n64_rsp_mfc0(t.m, 11, 10) & 0x702u, 0x702u);
    CHECK_EQ(rl_n64_rsp_mfc0(t.m, 10, 10), 0x1008u);
    rl_n64_rsp_mtc0(t.m, 11, 4, 10);
    CHECK_EQ(rl_n64_rsp_mfc0(t.m, 10, 12), 0x1018u);
    CHECK_EQ(rl_n64_rsp_mfc0(t.m, 10, 14), 0x2008u);
    CHECK_EQ(rl_n64_rsp_mfc0(t.m, 11, 14) & 0x700u, 0x100u);
    rl_n64_rsp_mtc0(t.m, 11, 32, 14);
    CHECK_EQ(rl_n64_rsp_mfc0(t.m, 11, 20) & 0x744u, 4u);
    mach_free(&t);
}

TEST(n64_dp_xbus_wraps_and_backpressures_a_tmem_load)
{
    mach t = mach_new(0x2000);
    rl_n64_write(t.m, 0x04000FF8u, 4, 0x30000000u);
    rl_n64_write(t.m, 0x04000FFCu, 4, 0x000FC000u);
    rl_n64_write(t.m, 0x04000100u, 4, 0x29000000u);
    rl_n64_rsp_mtc0(t.m, 11, 2, 0);
    rl_n64_rsp_mtc0(t.m, 8, 0xFF8, 0);
    rl_n64_rsp_mtc0(t.m, 9, 0x1108, 0);
    CHECK_EQ(rl_n64_rsp_mfc0(t.m, 10, 45), 0x1100u);
    CHECK_EQ(rl_n64_rsp_mfc0(t.m, 11, 45) & 0x1F1u, 0x171u);
    CHECK_EQ(rl_n64_rsp_mfc0(t.m, 15, 66), 64u);
    CHECK_EQ(rl_n64_rsp_mfc0(t.m, 10, 67), 0x1108u);
    CHECK_EQ(rl_n64_rsp_mfc0(t.m, 11, 99) & 0x1F1u, 0x81u);
    CHECK_EQ(rl_n64_read(t.m, 0x04300008u, 4) & 0x20u, 0x20u);
    mach_free(&t);
}

TEST(n64_dp_runs_whole_commands_and_raises_its_interrupt_at_sync_full)
{
    static const rl_n64_rdp_ops ops = {rdp_command, rdp_sync, NULL, NULL, NULL, NULL};
    mach t = mach_new(0x2000);
    rdp_seen r = {0};
    rl_n64_set_rdp(t.m, &ops, &r);
    put64(t.m, 0x1000, 0x3600000000000000ull);
    put64(t.m, 0x1008, 0x0800000000000001ull);
    put64(t.m, 0x1010, 0);
    put64(t.m, 0x1018, 0);
    put64(t.m, 0x1020, 0);
    put64(t.m, 0x1028, 0x2900000000000000ull);
    rl_n64_write(t.m, 0x04100000u, 4, 0x1000u);
    rl_n64_write(t.m, 0x04100004u, 4, 0x1018u);
    advance(&t, 6);
    CHECK_EQ(r.commands, 1);
    CHECK_EQ(r.syncs, 0);
    CHECK_EQ(rl_n64_read(t.m, 0x04100008u, 4), 0x1018u);
    CHECK_EQ(rl_n64_read(t.m, 0x04300008u, 4) & 0x20u, 0);
    CHECK_EQ(rl_n64_read(t.m, 0x0410000Cu, 4) & 0xE8u, 0xE8u);
    rl_n64_write(t.m, 0x04100004u, 4, 0x1030u);
    advance(&t, 6);
    CHECK_EQ(r.commands, 3);
    CHECK_EQ(r.words, 2 + 8 + 2);
    CHECK_EQ(r.first[0], 0x36000000u);
    CHECK_EQ(r.syncs, 1);
    CHECK_EQ(rl_n64_read(t.m, 0x04100008u, 4), 0x1030u);
    CHECK_EQ(rl_n64_read(t.m, 0x04300008u, 4) & 0x20u, 0x20u);
    CHECK_EQ(rl_n64_read(t.m, 0x0410000Cu, 4) & 0xE8u, 0x80u);
    CHECK_EQ(rl_n64_get_stats(t.m)->dp_submits, 2);
    mach_free(&t);
}

static bool rdp_crashed(void *user) { return ((rdp_seen *)user)->commands != 0; }

TEST(n64_dp_does_not_signal_sync_after_renderer_crashes)
{
    static const rl_n64_rdp_ops ops = {rdp_command, rdp_sync, rdp_crashed, NULL, NULL, NULL};
    mach t = mach_new(0x2000);
    rdp_seen r = {0};
    rl_n64_set_rdp(t.m, &ops, &r);
    put64(t.m, 0x1000, 0x3600000000000000ull);
    put64(t.m, 0x1008, 0x2900000000000000ull);
    rl_n64_write(t.m, 0x04100000u, 4, 0x1000u);
    rl_n64_write(t.m, 0x04100004u, 4, 0x1010u);
    advance(&t, 6);
    CHECK_EQ(r.commands, 1u);
    CHECK_EQ(r.syncs, 0u);
    CHECK_EQ(rl_n64_read(t.m, 0x04300008u, 4) & 0x20u, 0u);
    CHECK_EQ(rl_n64_read(t.m, 0x0410000Cu, 4) & 0x22u, 0x22u);
    rl_n64_write(t.m, 0x0410000Cu, 4, 0x4u);
    CHECK_EQ(rl_n64_read(t.m, 0x0410000Cu, 4) & 0x2u, 0x2u);
    CHECK_EQ(r.commands, 1u);
    mach_free(&t);
}

TEST(n64_dp_clock_counts_rcp_cycles_through_freeze_and_wraps)
{
    mach t = mach_new(0x2000);
    const uint32_t clock = 0x04100010u, status = 0x0410000Cu;
    advance(&t, 63u);
    CHECK_EQ(rl_n64_read(t.m, clock, 4), 42u);
    rl_n64_write(t.m, status, 4, 0x208u);
    CHECK_EQ(rl_n64_rsp_mfc0(t.m, 12u, 42u), 0u);
    advance(&t, 27u);
    CHECK_EQ(rl_n64_read(t.m, clock, 4), 18u);
    CHECK_EQ(rl_n64_rsp_mfc0(t.m, 12u, 60u), 18u);
    advance(&t, 3ull * (1u << 23));
    CHECK_EQ(rl_n64_read(t.m, clock, 4), 18u);
    mach_free(&t);
}

TEST(n64_dp_pipe_counter_reset_leaves_pipeline_active_until_sync)
{
    mach t = mach_new(0x2000);
    const uint32_t pipe = 0x04100018u, status = 0x0410000Cu;
    put64(t.m, 0x1000, 0x3600000000000000ull);
    put64(t.m, 0x1008, 0x2900000000000000ull);
    rl_n64_write(t.m, 0x04100000u, 4, 0x1000u);
    rl_n64_write(t.m, 0x04100004u, 4, 0x1008u);
    advance(&t, 18u);
    CHECK_EQ(rl_n64_read(t.m, pipe, 4), 12u);
    rl_n64_write(t.m, status, 4, 0x80u);
    CHECK_EQ(rl_n64_read(t.m, pipe, 4), 0u);
    CHECK_EQ(rl_n64_read(t.m, status, 4) & 0x20u, 0x20u);
    advance(&t, 30u);
    rl_n64_write(t.m, 0x04100004u, 4, 0x1010u);
    advance(&t, 3);
    CHECK_EQ(rl_n64_read(t.m, status, 4) & 0x20u, 0u);
    advance(&t, 90u);
    CHECK_EQ(rl_n64_read(t.m, pipe, 4), 22u);
    mach_free(&t);
}

TEST(n64_dps_span_diagnostics_apply_the_four_word_lane_masks)
{
    mach t = mach_new(0x2000);
    const uint32_t mode = 0x04200004u, addr = 0x04200008u, data = 0x0420000Cu;
    const uint32_t values[] = {0x12345678u, 0x9ABCDEF0u, 0x13579BDFu, 0x2468ACE0u};
    const uint32_t masks[] = {UINT32_MAX, UINT32_MAX, 0xFFu, 0u};
    rl_n64_write(t.m, mode, 4, 0xFFFFFFFFu);
    CHECK_EQ(rl_n64_read(t.m, mode, 4) & 1u, 1u);
    for (unsigned col = 0; col < 4; col++) {
        rl_n64_write(t.m, addr, 4, 0xFFFFFFFCu | col);
        CHECK_EQ(rl_n64_read(t.m, addr, 4), 0x7Cu | col);
        rl_n64_write(t.m, data, 4, values[col]);
    }
    rl_n64_write(t.m, mode, 4, 0u);
    rl_n64_write(t.m, addr, 4, 0x7Cu);
    rl_n64_write(t.m, data, 4, 0u);
    rl_n64_write(t.m, mode, 4, 1u);
    for (unsigned col = 0; col < 4; col++) {
        rl_n64_write(t.m, addr, 4, 0x7Cu | col);
        CHECK_EQ(rl_n64_read(t.m, data, 4), values[col] & masks[col]);
        rl_n64_write(t.m, addr, 4, col);
        CHECK_EQ(rl_n64_read(t.m, data, 4), 0u);
    }
    mach_free(&t);
}

static void vi_ntsc(rl_n64 *m, uint32_t control, uint32_t origin, uint32_t width, uint32_t intr)
{
    rl_n64_write(m, 0x04400000u, 4, control);
    rl_n64_write(m, 0x04400004u, 4, origin);
    rl_n64_write(m, 0x04400008u, 4, width);
    rl_n64_write(m, 0x0440000Cu, 4, intr);
    rl_n64_write(m, 0x04400014u, 4, 0x03E52239u);
    rl_n64_write(m, 0x04400018u, 4, 0x20Du);
    rl_n64_write(m, 0x0440001Cu, 4, 0xC15u);
    rl_n64_write(m, 0x04400020u, 4, 0x0C150C15u);
    rl_n64_write(m, 0x04400024u, 4, 0x006C02ECu);
    rl_n64_write(m, 0x04400028u, 4, 0x002501FFu);
    rl_n64_write(m, 0x0440002Cu, 4, 0x000E0204u);
    rl_n64_write(m, 0x04400030u, 4, 0x200u);
    rl_n64_write(m, 0x04400034u, 4, 0x400u);
}

TEST(n64_vi_counts_lines_and_interrupts_at_its_line)
{
    mach t = mach_new(0x2000);
    rl_n64_write(t.m, 0x0430000Cu, 4, 0x80u);
    vi_ntsc(t.m, 0x3002u, 0x100000u, 320u, 0x200u);
    uint64_t line = (uint64_t)0xC16u * RL_N64_HZ / 48681818u;
    uint32_t seen = 0, last = 0;
    bool irq = false;
    for (unsigned i = 0; i < 600 && !irq; i++) {
        advance(&t, line);
        uint32_t v = rl_n64_read(t.m, 0x04400010u, 4);
        if (v != last)
            seen++;
        last = v;
        irq = rl_n64_irq_pending(t.m) == RL_N64_IRQ_VI;
    }
    CHECK(irq);
    CHECK_EQ(last >> 1, 0x100u);
    CHECK(seen > 200);
    rl_n64_write(t.m, 0x04400010u, 4, 0);
    CHECK_EQ(rl_n64_irq_pending(t.m), 0);
    mach_free(&t);
}

TEST(n64_vi_mpal_uses_its_slower_video_clock)
{
    mach ntsc = mach_new_region(0x2000, 'E');
    mach mpal = mach_new_region(0x2000, 'B');
    mach *const consoles[] = {&ntsc, &mpal};
    const uint64_t span = 200u * 3090u * (uint64_t)RL_N64_HZ;
    const uint64_t mid = (span / 48681818u + span / 48628316u) / 2u;
    for (unsigned i = 0; i < 2; i++) {
        mach *t = consoles[i];
        vi_ntsc(t->m, 0x3002u, 0x100000u, 320u, 0x3FFu);
        rl_n64_write(t->m, 0x0440001Cu, 4, 3089u);
        rl_n64_write(t->m, 0x04400020u, 4, 3090u << 16 | 3090u);
        advance(t, mid);
        CHECK_EQ(rl_n64_read(t->m, 0x04400010u, 4), (201u - i) * 2u);
        rl_n64_write(t->m, 0x04500010u, 4, 1023u);
        CHECK_EQ(rl_n64_ai_rate(t->m), (i ? 48628316u : 48681818u) / 1024u);
        const rl_n64_boot_info boot = {.entry = 0x80000400u, .cic = 6102};
        rl_n64_boot(t->m, &boot);
        CHECK_EQ(rl_n64_read(t->m, 0x300u, 4), i + 1u);
        mach_free(t);
    }
}

static void check_vi_slot(mach *t, unsigned index, uint32_t expected)
{
    rl_n64_write(t->m, 0x04400038u, 4, index);
    uint32_t value = rl_n64_read(t->m, 0x0440003Cu, 4);
    CHECK_EQ(rl_n64_read(t->m, 0x04400038u, 4), index & 127u);
    CHECK_EQ(value, expected);
}

static void vi_stage(mach *t, unsigned index, uint32_t value)
{
    rl_n64_write(t->m, 0x04400038u, 4, index);
    rl_n64_write(t->m, 0x0440003Cu, 4, value);
    CHECK_EQ(rl_n64_read(t->m, 0x04400038u, 4), index & 127u);
}

TEST(n64_vi_fourth_slot_commits_the_staged_group)
{
    mach t = mach_new(0x2000);
    const uint32_t ctrl = 0x04400000u;
    rl_n64_write(t.m, ctrl, 4, 0x3B80u);
    for (unsigned i = 0; i < 128; ++i)
        vi_stage(&t, i, 0xC35A2400u + i);
    for (unsigned i = 0; i < 128; i += 4) {
        check_vi_slot(&t, i, 0xC35A2400u + i);
        check_vi_slot(&t, i + 1, 0xC35A2401u + i);
        check_vi_slot(&t, i + 2, i + 2);
        check_vi_slot(&t, i + 3, 0u);
    }
    vi_stage(&t, 0xFFFFFFF0u, 0xFEED1234u);
    vi_stage(&t, 0x71, 0x11224488u);
    vi_stage(&t, 0x72, 0xABCDEF97u);
    check_vi_slot(&t, 0x70, 0xC35A2470u);
    check_vi_slot(&t, 0x71, 0xC35A2471u);
    check_vi_slot(&t, 0x72, 0x72u);
    vi_stage(&t, 0x73, 0);
    check_vi_slot(&t, 0x70, 0xFEED1234u);
    check_vi_slot(&t, 0x71, 0x11224488u);
    check_vi_slot(&t, 0x72, 0x97u);
    check_vi_slot(&t, 0x73, 0u);
    check_vi_slot(&t, 0x10, 0xC35A2410u);
    rl_n64_write(t.m, ctrl, 4, 0x800u);
    for (unsigned i = 0x70; i <= 0x73; ++i)
        vi_stage(&t, i, 0xBAD0CAFEu);
    check_vi_slot(&t, 0x70, 0u);
    rl_n64_write(t.m, ctrl, 4, 0x880u);
    check_vi_slot(&t, 0x70, 0xFEED1234u);
    mach_free(&t);
}

typedef struct vi_seen {
    uint32_t regs[14];
    unsigned writes, frames;
    uint8_t picture[2 * 1 * 4];
} vi_seen;

static void vi_reg(void *user, unsigned index, uint32_t value)
{
    vi_seen *v = user;
    v->regs[index] = value;
    v->writes++;
}

static void vi_frame(void *user, unsigned field)
{
    (void)field;
    ((vi_seen *)user)->frames++;
}

static const uint8_t *vi_picture(void *user, uint32_t *w, uint32_t *h)
{
    vi_seen *v = user;
    if (!v->frames)
        return NULL;
    *w = 2;
    *h = 1;
    return v->picture;
}

TEST(n64_a_renderer_with_a_vi_side_sees_every_register_and_frame_and_gives_the_picture)
{
    static const rl_n64_rdp_ops ops = {rdp_command, rdp_sync, NULL, vi_reg, vi_frame, vi_picture};
    mach t = mach_new(0x2000);
    vi_seen v = {.picture = {1, 2, 3, 0xFF, 4, 5, 6, 0xFF}};
    rl_n64_set_rdp(t.m, &ops, &v);
    static uint8_t rgb[640 * 576 * 3];
    uint32_t w = 0, h = 0;
    vi_ntsc(t.m, 0x3002u, 0x100000u, 320u, 0x200u);
    CHECK_EQ(v.writes, 13);
    CHECK_EQ(v.regs[1], 0x100000u);
    CHECK_EQ(v.regs[10], 0x002501FFu);
    CHECK(!rl_n64_scanout(t.m, rgb, 640 * 576, &w, &h));
    advance(&t, RL_N64_HZ / 30u);
    CHECK(v.frames >= 1);
    rgb[0] = 0;
    CHECK(!rl_n64_scanout(t.m, rgb, 1, &w, &h));
    CHECK_EQ(w * h, 2);
    CHECK_EQ(rgb[0], 0);
    CHECK(rl_n64_scanout(t.m, rgb, 2, &w, &h));
    CHECK_EQ(w, 2);
    CHECK_EQ(h, 1);
    CHECK_EQ(rgb[0], 1);
    CHECK_EQ(rgb[3], 4);
    CHECK_EQ(rgb[5], 6);
    mach_free(&t);
}

TEST(n64_framebuffer_reads_rgba5551_and_rgba8888_raw)
{
    mach t = mach_new(0x2000);
    vi_ntsc(t.m, 0x3002u, 0x1000u, 320u, 0x200u);
    uint8_t *ram = rl_n64_rdram(t.m);
    ram[(0x1000) ^ 3] = 0xF8;
    ram[(0x1001) ^ 3] = 0x01;
    static uint8_t rgb[640 * 576 * 3];
    uint32_t w = 0, h = 0;
    CHECK(rl_n64_framebuffer(t.m, rgb, &w, &h));
    CHECK_EQ(w, 320);
    CHECK_EQ(h, 237);
    CHECK_EQ(rgb[0], 0xFF);
    CHECK_EQ(rgb[1], 0);
    vi_ntsc(t.m, 0x3003u, 0x2000u, 640u, 0x200u);
    rl_n64_write(t.m, 0x04400030u, 4, 0x400u);
    ram[(0x2000) ^ 3] = 1;
    ram[(0x2001) ^ 3] = 2;
    ram[(0x2002) ^ 3] = 3;
    CHECK(rl_n64_framebuffer(t.m, rgb, &w, &h));
    CHECK_EQ(w, 640);
    CHECK_EQ(rgb[0], 1);
    CHECK_EQ(rgb[2], 3);
    rl_n64_write(t.m, 0x04400000u, 4, 0);
    CHECK(!rl_n64_framebuffer(t.m, rgb, &w, &h));
    mach_free(&t);
}

/** @brief The RGB of output pixel (x, y). */
static uint32_t out_px(const uint8_t *rgb, uint32_t w, uint32_t x, uint32_t y)
{
    const uint8_t *p = rgb + ((size_t)y * w + x) * 3u;
    return (uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2];
}

TEST(n64_scanout_places_the_picture_in_the_ntsc_output)
{
    mach t = mach_new(0x2000);
    static uint8_t rgb[640 * 576 * 3];
    uint32_t w = 0, h = 0;
    CHECK(!rl_n64_scanout(t.m, rgb, 640 * 576, &w, &h));
    vi_ntsc(t.m, 0x3002u, 0x1000u, 320u, 0x200u);
    uint8_t *ram = rl_n64_rdram(t.m);
    ram[(0x1008) ^ 3] = 0xF8;
    ram[(0x1009) ^ 3] = 0x01;
    CHECK(rl_n64_scanout(t.m, rgb, 640 * 576, &w, &h));
    CHECK_EQ(w, 640);
    CHECK_EQ(h, 480);
    CHECK_EQ(out_px(rgb, w, 8u, 3u), 0xFF0000u);
    CHECK_EQ(out_px(rgb, w, 9u, 3u), 0xFF0000u);
    CHECK_EQ(out_px(rgb, w, 7u, 3u), 0u);
    CHECK_EQ(out_px(rgb, w, 10u, 3u), 0u);
    CHECK_EQ(out_px(rgb, w, 8u, 2u), 0u);
    mach_free(&t);
}

TEST(n64_scanout_scales_with_the_scale_registers)
{
    mach t = mach_new(0x2000);
    static uint8_t rgb[640 * 576 * 3];
    uint32_t w = 0, h = 0;
    vi_ntsc(t.m, 0x3003u, 0x2000u, 640u, 0x200u);
    uint8_t *ram = rl_n64_rdram(t.m);
    for (unsigned i = 0; i < 32; i++) {
        ram[(0x2000 + i * 4 + 0) ^ 3] = (uint8_t)(10 + i);
        ram[(0x2000 + i * 4 + 1) ^ 3] = 0;
        ram[(0x2000 + i * 4 + 2) ^ 3] = 0;
    }
    rl_n64_write(t.m, 0x04400030u, 4, 0x400u);
    CHECK(rl_n64_scanout(t.m, rgb, 640 * 576, &w, &h));
    CHECK_EQ(out_px(rgb, w, 8u, 3u), 18u << 16);
    CHECK_EQ(out_px(rgb, w, 9u, 3u), 19u << 16);
    CHECK_EQ(out_px(rgb, w, 13u, 3u), 23u << 16);
    rl_n64_write(t.m, 0x04400030u, 4, 0x200u);
    CHECK(rl_n64_scanout(t.m, rgb, 640 * 576, &w, &h));
    CHECK_EQ(out_px(rgb, w, 8u, 3u), 14u << 16);
    CHECK_EQ(out_px(rgb, w, 9u, 3u), 14u << 16);
    CHECK_EQ(out_px(rgb, w, 10u, 3u), 15u << 16);
    CHECK_EQ(out_px(rgb, w, 15u, 3u), 17u << 16);
    mach_free(&t);
}

TEST(n64_scanout_of_an_interlaced_picture_draws_one_field_per_frame)
{
    mach t = mach_new(0x2000);
    static uint8_t rgb[640 * 576 * 3];
    uint32_t w = 0, h = 0;
    vi_ntsc(t.m, 0x3003u | 0x40u, 0x2000u, 640u, 0x200u);
    rl_n64_write(t.m, 0x04400018u, 4, 0x20Cu);
    uint8_t *ram = rl_n64_rdram(t.m);
    for (unsigned i = 0; i < 640u * 480u; i++) {
        ram[(0x2000 + i * 4u) ^ 3] = (uint8_t)(i / 640u);
        ram[(0x2000 + i * 4u + 2u) ^ 3] = 1;
    }
    rl_n64_write(t.m, 0x04400030u, 4, 0x400u);
    CHECK(rl_n64_scanout(t.m, rgb, 640 * 576, &w, &h));
    uint32_t drawn = 0, blank = 0;
    for (uint32_t y = 4; y < 20; y++) {
        if (out_px(rgb, w, 20, y))
            drawn++;
        else
            blank++;
    }
    CHECK_EQ(drawn, 8);
    CHECK_EQ(blank, 8);
    mach_free(&t);
}

TEST(n64_pal_roms_scan_out_640_by_576)
{
    mach t = mach_new(0x2000);
    t.rom[0x3E] = 'P';
    rl_n64_destroy(t.m);
    rl_sched_destroy(t.s);
    t.s = rl_sched_create(NULL);
    t.k = rl_sched_add_cpu(t.s, 1);
    t.m = rl_n64_create(t.rom, 0x2000);
    rl_n64_attach(t.m, t.s, t.k);
    rl_n64_mi_lower(t.m, RL_N64_IRQ_ALL);
    static uint8_t rgb[640 * 576 * 3];
    uint32_t w = 0, h = 0;
    vi_ntsc(t.m, 0x3002u, 0x1000u, 320u, 0x200u);
    CHECK(rl_n64_scanout(t.m, rgb, 640 * 576, &w, &h));
    CHECK_EQ(w, 640);
    CHECK_EQ(h, 576);
    mach_free(&t);
}

TEST(n64_boot_places_the_game_and_the_boot_words)
{
    mach t = mach_new(0x102000);
    t.rom[0x3E] = 'E';
    rl_n64_boot_info b = {.cic = 6102, .entry = 0x80000400u};
    rl_n64_boot(t.m, &b);
    CHECK(ram_eq(t.m, 0x400, t.rom + 0x1000, 0x100000));
    CHECK_EQ(rl_n64_read(t.m, 0x318u, 4), RL_N64_RDRAM_SIZE);
    CHECK_EQ(rl_n64_read(t.m, 0x300u, 4), 1u);
    CHECK_EQ(rl_n64_read(t.m, 0x04000000u, 4), 0x80371240u);
    CHECK_EQ(rl_n64_read(t.m, 0x04600014u, 4), 0x40u);
    CHECK_EQ(rl_n64_read(t.m, 0x04600018u, 4), 0x12u);
    mach_free(&t);
    t = mach_new(0x102000);
    b.cic = 6105;
    rl_n64_boot(t.m, &b);
    CHECK_EQ(rl_n64_read(t.m, 0x3F0u, 4), RL_N64_RDRAM_SIZE);
    CHECK_EQ(rl_n64_read(t.m, 0x318u, 4), 0);
    mach_free(&t);
}

static void mi_repeat_subword(unsigned offset, unsigned size, const uint8_t expected[12])
{
    mach t = mach_new(0x2000);
    const uint64_t operand = UINT64_C(0x0123456789ABCDEF);
    static const uint8_t original[] = {0x96, 0x96, 0x96, 0x96, 0x96, 0x96,
                                       0x96, 0x96, 0x96, 0x96, 0x96, 0x96};
    rl_n64_rdram_put(t.m, 0x3100u, original, sizeof original);
    rl_n64_write(t.m, 0x04300000u, 4, 0x112u);
    CHECK(rl_n64_repeat_write(t.m, 0x3100u + offset, size, operand));
    CHECK_EQ(rl_n64_read(t.m, 0x04300000u, 4), 0x12u);
    CHECK(ram_eq(t.m, 0x3100u, expected, sizeof original));
    mach_free(&t);
}

TEST(n64_mi_repeat_uses_the_documented_uncached_byte_lanes)
{
    static const uint8_t expected[] = {0x96, 0xCD, 0xEF, 0, 0xAB, 0xCD, 0xEF, 0, 0xAB, 0xCD, 0xEF, 0};
    mi_repeat_subword(1, 1, expected);
}

TEST(n64_mi_repeat_uses_the_documented_uncached_halfword_lanes)
{
    static const uint8_t expected[] = {0x96, 0x96, 0, 0, 0xCD, 0xEF, 0, 0, 0xCD, 0xEF, 0, 0};
    mi_repeat_subword(2, 2, expected);
}

TEST(n64_mi_repeat_writeback_uses_the_last_eight_bytes_of_the_dirty_line)
{
    mach t = mach_new(0x2000);
    static uint32_t tags[RL_N64_DCACHE_LINES];
    memset(tags, 0, sizeof tags);
    rl_n64_set_dcache(t.m, tags);
    uint32_t address = 0x2100u, index = 0x10u;
    uint32_t dirty = 0x2000u | RL_N64_DCACHE_VALID | RL_N64_DCACHE_DIRTY;
    rl_n64_dline_changed(t.m, index, 0, dirty, true);
    tags[index] = dirty;
    static const uint8_t pending[16] = {1, 2, 3, 4, 5, 6, 7, 8, 31, 32, 33, 34, 35, 36, 37, 38};
    for (unsigned i = 0; i < sizeof pending; ++i)
        rl_n64_rdram(t.m)[(address + i) ^ 3u] = pending[i];
    rl_n64_write(t.m, 0x04300000u, 4, 0x117u);
    uint8_t result[25];
    rl_n64_rdram_get(t.m, address, result, sizeof result);
    for (unsigned i = 0; i < sizeof result; ++i)
        CHECK_EQ(result[i], 0u);
    rl_n64_dline_changed(t.m, index, dirty, 0, true);
    tags[index] = 0;
    rl_n64_rdram_get(t.m, address, result, sizeof result);
    for (unsigned i = 0; i < sizeof result - 1; ++i)
        CHECK_EQ(result[i], pending[8 + (i & 7u)]);
    CHECK_EQ(result[24], 0u);
    CHECK_EQ(rl_n64_read(t.m, 0x04300000u, 4), 0x17u);
    rl_n64_set_dcache(t.m, NULL);
    mach_free(&t);
}

TEST(n64_dma_sees_rdram_not_the_cpus_dirty_lines_and_the_cpu_sees_its_lines_until_dropped)
{
    mach t = mach_new(0x2000);
    static uint32_t tags[RL_N64_DCACHE_LINES];
    memset(tags, 0, sizeof tags);
    rl_n64_set_dcache(t.m, tags);
    uint8_t *ram = rl_n64_rdram(t.m);
    const uint8_t old[4] = {1, 2, 3, 4}, dma[4] = {9, 9, 9, 9};
    uint8_t got[4];
    rl_n64_rdram_put(t.m, 0x2100u, old, 4);

    uint32_t line = 0x2000u | RL_N64_DCACHE_VALID | RL_N64_DCACHE_DIRTY;
    rl_n64_dline_changed(t.m, 0x010u, 0, line, true);
    tags[0x010] = line;
    ram[0x2100u ^ 3u] = 0xAA;
    rl_n64_rdram_get(t.m, 0x2100u, got, 4);
    CHECK(memcmp(got, old, 4) == 0);

    rl_n64_rdram_put(t.m, 0x2104u, dma, 4);
    CHECK_EQ(ram[0x2104u ^ 3u], 0);
    rl_n64_rdram_get(t.m, 0x2104u, got, 4);
    CHECK(memcmp(got, dma, 4) == 0);

    rl_n64_dline_changed(t.m, 0x010u, line, line & ~RL_N64_DCACHE_DIRTY, true);
    tags[0x010] = line & ~RL_N64_DCACHE_DIRTY;
    rl_n64_rdram_get(t.m, 0x2100u, got, 4);
    CHECK_EQ(got[0], 0xAA);
    CHECK_EQ(ram[0x2104u ^ 3u], 0);

    rl_n64_rdram_put(t.m, 0x2108u, dma, 4);
    CHECK_EQ(ram[0x2108u ^ 3u], 0);
    rl_n64_rdram_get(t.m, 0x2108u, got, 4);
    CHECK(memcmp(got, dma, 4) == 0);
    rl_n64_dline_changed(t.m, 0x010u, tags[0x010], 0, true);
    tags[0x010] = 0;
    CHECK_EQ(ram[0x2108u ^ 3u], 9);
    CHECK_EQ(ram[0x2100u ^ 3u], 0xAA);

    rl_n64_dline_changed(t.m, 0x010u, 0, line, true);
    tags[0x010] = line;
    ram[0x210Cu ^ 3u] = 0x55;
    rl_n64_dline_changed(t.m, 0x010u, line, line & ~RL_N64_DCACHE_VALID, false);
    tags[0x010] = 0;
    CHECK_EQ(ram[0x210Cu ^ 3u], 0);

    rl_n64_set_dcache(t.m, NULL);
    mach_free(&t);
}

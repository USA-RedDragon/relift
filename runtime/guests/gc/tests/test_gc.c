/**
 * @file test_gc.c
 * @brief The GameCube machine: the MEM1 windows, the DOL boot and its
 * refusals, and the IPL chip's debug UART driven the way libogc's
 * WriteUARTN drives it.
 */
#include "runner.h"

#include "gc.h"
#include "gxcopy.h"

#include <string.h>

TEST(gc_gx_stores_whole_rows_only_in_mem1)
{
    uint8_t bytes[5] = { 1, 2, 3, 4, 5 };
    const uint8_t row[] = { 8, 9 };
    gx_memory mem = { .bytes = bytes, .size = 4 };
    CHECK(!gx_store(mem, UINT64_MAX, row, sizeof row));
    CHECK(!gx_store(mem, 3, row, sizeof row));
    CHECK_EQ(bytes[3], 4);
    CHECK(gx_store(mem, 2, row, sizeof row));
    CHECK_EQ(bytes[1], 2);
    CHECK_EQ(bytes[2], 8);
    CHECK_EQ(bytes[3], 9);
    CHECK_EQ(bytes[4], 5);
}

static void put(uint8_t *f, unsigned off, uint32_t v)
{
    f[off] = (uint8_t)(v >> 24);
    f[off + 1] = (uint8_t)(v >> 16);
    f[off + 2] = (uint8_t)(v >> 8);
    f[off + 3] = (uint8_t)v;
}

static uint32_t get(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

/* A DOL with one text section of 0x20 bytes at 0x80003100 and one data
 * section of 0x20 bytes at 0x80004000, entry 0x80003104. */
static void dol(uint8_t f[0x140])
{
    memset(f, 0, 0x140);
    put(f, 0x00, 0x100);
    put(f, 0x48, 0x80003100u);
    put(f, 0x90, 0x20);
    put(f, 0x1C, 0x120);
    put(f, 0x64, 0x80004000u);
    put(f, 0xAC, 0x20);
    put(f, 0xD8, 0x80005000u);
    put(f, 0xDC, 0x100);
    put(f, 0xE0, 0x80003104u);
    for (int i = 0; i < 0x40; i++)
        f[0x100 + i] = (uint8_t)(i + 1);
}

TEST(gc_efb_maps_only_aligned_colour_and_depth_words_without_a_renderer)
{
    rl_gc *m = rl_gc_create();
    CHECK(m);
    rl_gc_write(m, 0xC8000000u, 4, 0xFF010203u);
    CHECK_EQ(rl_gc_read(m, 0x08400000u, 4), 0);
    CHECK_EQ(rl_gc_unmapped(m), 0);
    rl_gc_write(m, 0xC8000002u, 4, 0);
    rl_gc_write(m, 0xC8000000u, 2, 0);
    CHECK_EQ(rl_gc_read(m, 0xC8800000u, 4), 0);
    CHECK_EQ(rl_gc_unmapped(m), 3);
    rl_gc_destroy(m);
}

TEST(gc_mem1_has_a_cached_an_uncached_and_a_physical_window)
{
    CHECK_EQ(rl_gc_mem1_offset(0x80000000u, 4), 0);
    CHECK_EQ(rl_gc_mem1_offset(0xC0001234u, 2), 0x1234);
    CHECK_EQ(rl_gc_mem1_offset(0x817FFFFCu, 4), 0x17FFFFC);
    CHECK_EQ(rl_gc_mem1_offset(0x817FFFFEu, 4), -1);
    CHECK_EQ(rl_gc_mem1_offset(0xCC006800u, 4), -1);
    CHECK_EQ(rl_gc_mem1_offset(0x00001000u, 4), 0x1000); /* the physical window */
    CHECK_EQ(rl_gc_mem1_offset(0x017FFFFEu, 4), -1);
    CHECK_EQ(rl_gc_mem1_offset(0x40000000u, 4), -1);
    CHECK(rl_gc_is_mem1(0x80003100u, 4));
}

TEST(gc_boot_lays_the_dol_and_the_low_memory_globals)
{
    uint8_t f[0x140];
    dol(f);
    rl_gc *m = rl_gc_create();
    CHECK(m != NULL);
    uint32_t entry = 0;
    CHECK_EQ(rl_gc_boot_dol(m, f, sizeof f, &entry), RL_GC_BOOT_OK);
    CHECK_EQ(entry, 0x80003104u);
    const uint8_t *mem = rl_gc_mem1(m);
    CHECK(memcmp(mem + 0x3100, f + 0x100, 0x20) == 0);
    CHECK(memcmp(mem + 0x4000, f + 0x120, 0x20) == 0);
    CHECK_EQ(get(mem + 0x20), 0x0D15EA5Eu);
    CHECK_EQ(get(mem + 0x28), RL_GC_MEM1_SIZE);
    CHECK_EQ(get(mem + 0xF8), RL_GC_BUS_HZ);
    CHECK_EQ(get(mem + 0xFC), RL_GC_CPU_HZ);
    rl_gc_destroy(m);
}

TEST(gc_boot_refuses_broken_dols)
{
    uint8_t f[0x140];
    rl_gc *m = rl_gc_create();
    uint32_t entry;
    CHECK_EQ(rl_gc_boot_dol(m, f, 0x40, &entry), RL_GC_BOOT_SHORT);
    dol(f);
    put(f, 0xE0, 0x80004000u);
    CHECK_EQ(rl_gc_boot_dol(m, f, sizeof f, &entry), RL_GC_BOOT_ENTRY);
    dol(f);
    put(f, 0xAC, 0x1000);
    CHECK_EQ(rl_gc_boot_dol(m, f, sizeof f, &entry), RL_GC_BOOT_SECTION_OUTSIDE_FILE);
    dol(f);
    put(f, 0x64, 0x90000000u);
    CHECK_EQ(rl_gc_boot_dol(m, f, sizeof f, &entry), RL_GC_BOOT_OUTSIDE_MEM1);
    rl_gc_destroy(m);
}

enum { CSR = 0xCC006800u, CR = 0xCC00680Cu, DATA = 0xCC006810u };

static void imm_write(rl_gc *m, uint32_t v, unsigned n)
{
    rl_gc_write(m, DATA, 4, v);
    rl_gc_write(m, CR, 4, (n - 1) << 4 | 1u << 2 | 1u);
    CHECK_EQ(rl_gc_read(m, CR, 4) & 1u, 0);
}

static void got(void *user, uint8_t b)
{
    size_t *n = user;
    (*n)++;
    (void)b;
}

TEST(gc_the_ipl_chips_uart_takes_writes_to_its_address)
{
    rl_gc *m = rl_gc_create();
    size_t seen = 0;
    rl_gc_set_uart(m, got, &seen);
    rl_gc_write(m, CSR, 4, 1u << 8 | 3u << 4);
    imm_write(m, 0xA0010000u, 4);
    imm_write(m, 0x68692100u, 3); /* "hi!" */
    imm_write(m, 0x0D000000u, 1);
    rl_gc_write(m, CSR, 4, 0);
    /* A write to another IPL address (the SRAM) is not UART output. */
    rl_gc_write(m, CSR, 4, 1u << 8 | 3u << 4);
    imm_write(m, 0xA0000100u, 4);
    imm_write(m, 0x41424344u, 4);
    rl_gc_write(m, CSR, 4, 0);
    /* Nor is a write with another device selected. */
    rl_gc_write(m, CSR, 4, 1u << 7 | 3u << 4);
    imm_write(m, 0xA0010000u, 4);
    imm_write(m, 0x41424344u, 4);
    rl_gc_write(m, CSR, 4, 0);
    size_t n;
    const uint8_t *b = rl_gc_uart_bytes(m, &n);
    CHECK_EQ(n, 4);
    CHECK(memcmp(b, "hi!\r", 4) == 0);
    CHECK_EQ(seen, 4);
    CHECK_EQ(rl_gc_unmapped(m), 0);
    CHECK_EQ(rl_gc_read(m, 0xCC008000u, 4), 0); /* the gather pipe: not mapped */
    CHECK_EQ(rl_gc_unmapped(m), 1);
    rl_gc_destroy(m);
}
TEST(gc_ipl_sram_defaults_to_valid_stereo_settings)
{
    rl_gc *m = rl_gc_create();
    CHECK(m != NULL);
    rl_gc_write(m, CSR, 4, 1u << 8 | 3u << 4);
    imm_write(m, 0x20000100u, 4);
    rl_gc_write(m, CSR + 4, 4, 0x4000);
    rl_gc_write(m, CSR + 8, 4, 64);
    rl_gc_write(m, CR, 4, 3);
    const uint8_t *s = rl_gc_mem1(m) + 0x4000;
    CHECK_EQ(s[19] & 4, 4);
    uint32_t sum = 0, inv = 0;
    for (unsigned off = 12; off < 20; off += 2) {
        uint32_t value = (uint32_t)s[off] << 8 | s[off + 1];
        sum += value;
        inv += ~value;
    }
    CHECK_EQ(s[0] << 8 | s[1], sum & 0xffff);
    CHECK_EQ(s[2] << 8 | s[3], inv & 0xffff);
    rl_gc_destroy(m);
}

TEST(gc_the_ipl_chips_rtc_reads_the_machines_seconds_since_2000)
{
    rl_gc *m = rl_gc_create();
    rl_gc_set_rtc(m, 1767225600u); /* 2026-01-01 */
    for (int k = 0; k < 2; k++) { /* each read selects the chip afresh, as libogc does twice */
        rl_gc_write(m, CSR, 4, 1u << 8 | 3u << 4);
        imm_write(m, 0x20000000u, 4); /* the RTC read command */
        rl_gc_write(m, CSR + 0x10, 4, 0);
        rl_gc_write(m, CSR + 0xC, 4, 1u | 0u << 2 | 3u << 4); /* immediate read, 4 bytes */
        CHECK_EQ(rl_gc_read(m, CSR + 0x10, 4), 1767225600u - 946684800u);
        rl_gc_write(m, CSR, 4, 0);
    }
    /* The SRAM's address is not the clock. */
    rl_gc_write(m, CSR, 4, 1u << 8 | 3u << 4);
    imm_write(m, 0x20000100u, 4);
    rl_gc_write(m, CSR + 0xC, 4, 1u | 0u << 2 | 3u << 4);
    CHECK(rl_gc_read(m, CSR + 0x10, 4) != 1767225600u - 946684800u);
    rl_gc_destroy(m);
}

TEST(gc_the_locked_cache_is_its_own_store_and_dma_moves_lines)
{
    rl_gc *m = rl_gc_create();
    uint8_t *mem1 = rl_gc_mem1(m);
    for (int i = 0; i < 0x100; i++)
        mem1[0x10000 + i] = (uint8_t)i;
    /* A store through the 0xE0000000 window reaches the locked cache, not MEM1. */
    rl_gc_write(m, 0xE0000040u, 4, 0x11223344u);
    CHECK_EQ(rl_gc_read(m, 0xE0000040u, 4), 0x11223344u);
    CHECK_EQ(rl_gc_lc(m)[0x40], 0x11);
    CHECK_EQ(mem1[0x40], 0);
    CHECK_EQ(rl_gc_unmapped(m), 0);
    /* Load 2 lines from MEM1 0x10000 (cached address) to the locked cache at 0x100. */
    CHECK_EQ(rl_gc_lc_dma(m, 0x80010000u, 0xE0000100u | 2u << 2 | 0x10u | 2u), 0);
    CHECK(memcmp(rl_gc_lc(m) + 0x100, mem1 + 0x10000, 64) == 0);
    CHECK_EQ(rl_gc_lc(m)[0x140], 0);
    /* Store them back to MEM1 0x20000 (physical address). */
    CHECK_EQ(rl_gc_lc_dma(m, 0x00020000u, 0xE0000100u | 2u << 2 | 2u), 0);
    CHECK(memcmp(mem1 + 0x20000, mem1 + 0x10000, 64) == 0);
    CHECK_EQ(mem1[0x20040], 0);
    /* Without DMA_T nothing moves; a length of 0 lines is 128. */
    CHECK_EQ(rl_gc_lc_dma(m, 0x00030000u, 0xE0000000u | 0x10u), 0);
    CHECK_EQ(rl_gc_lc_dma(m, 0x00010000u, 0xE0000000u | 0x10u | 2u), 0);
    CHECK_EQ(rl_gc_lc(m)[0xFFF], mem1[0x10FFF]);
    CHECK_EQ(rl_gc_lc_dma(m, 0x017FFFE0u, 0xE0000000u | 1u << 2 | 0x10u | 2u), 0);
    CHECK_EQ(rl_gc_lc_dma(m, 0x01800000u, 0xE0000000u | 1u << 2 | 0x10u | 2u), -1);
    rl_gc_destroy(m);
}

TEST(gc_the_dsp_boot_mail_arrives_after_its_delay)
{
    rl_gc *m = rl_gc_create();
    CHECK(m != NULL);
    rl_gc_set_now(m, 1000);
    rl_gc_write(m, 0xCC00500Au, 2, 0x08ADu);
    CHECK_EQ(rl_gc_read(m, 0xCC00500Au, 2) & 1u, 0);
    CHECK_EQ(rl_gc_read(m, 0xCC005004u, 2), 0);
    rl_gc_set_now(m, 1000 + RL_GC_DSP_BOOT_DELAY - 1);
    CHECK_EQ(rl_gc_read(m, 0xCC005004u, 2), 0);
    rl_gc_set_now(m, 1000 + RL_GC_DSP_BOOT_DELAY);
    CHECK_EQ(rl_gc_read(m, 0xCC005004u, 2), 0x8071);
    CHECK_EQ(rl_gc_read(m, 0xCC005006u, 2), 0xFEED);
    CHECK_EQ(rl_gc_read(m, 0xCC005004u, 2), 0);
    rl_gc_destroy(m);
}

TEST(gc_the_pi_raises_the_external_line_for_a_masked_in_cause)
{
    rl_gc *m = rl_gc_create();
    CHECK(m != NULL);
    CHECK(!rl_gc_external(m));
    rl_gc_write(m, RL_GC_PI_INTMR, 4, 0x80u);
    CHECK_EQ(rl_gc_read(m, RL_GC_PI_INTMR, 4), 0x80u);
    CHECK(!rl_gc_external(m));
    rl_gc_destroy(m);
}

/* A display interrupt at half line hl of the frame: VCT = 1 + hl / 2, HCT past HLW for an odd half line. */
static void di_at(rl_gc *m, unsigned n, bool on, unsigned hl)
{
    rl_gc_write(m, RL_GC_VI_DI0 + 4u * n, 4, (on ? 0x10000000u : 0u) | (1u + hl / 2u) << 16 | (hl & 1u ? 430u : 1u));
}

TEST(gc_a_display_interrupt_fires_once_per_frame_at_its_half_line_until_written)
{
    rl_gc *m = rl_gc_create();
    CHECK(m != NULL);
    const uint64_t hl = RL_GC_VI_HALF_LINE, frame = (uint64_t)RL_GC_VI_FRAME_HALF_LINES * hl;
    rl_gc_write(m, RL_GC_PI_INTMR, 4, RL_GC_PI_VI);
    di_at(m, 0, true, 21);
    rl_gc_set_now(m, 21u * hl - 1u);
    CHECK(!rl_gc_external(m));
    CHECK_EQ(rl_gc_read(m, RL_GC_VI_DI0, 2) & 0x8000u, 0);
    CHECK_EQ(rl_gc_vi_next(m), 21u * hl);
    rl_gc_set_now(m, 21u * hl);
    CHECK(rl_gc_external(m));
    CHECK_EQ(rl_gc_read(m, RL_GC_VI_DI0, 2) & 0x8000u, 0x8000u);
    CHECK_EQ(rl_gc_read(m, RL_GC_PI_INTSR, 4) & RL_GC_PI_VI, RL_GC_PI_VI);
    di_at(m, 0, true, 21); /* the handler's write */
    CHECK(!rl_gc_external(m));
    /* Not a field later (the old model's period): a frame later. */
    rl_gc_set_now(m, RL_GC_VI_FIELD + 21u * hl);
    CHECK(!rl_gc_external(m));
    CHECK_EQ(rl_gc_vi_next(m), frame + 21u * hl);
    rl_gc_set_now(m, frame + 21u * hl);
    CHECK(rl_gc_external(m));
    di_at(m, 0, false, 21); /* disabled */
    rl_gc_set_now(m, 5u * frame);
    CHECK(!rl_gc_external(m));
    CHECK_EQ(rl_gc_vi_next(m), UINT64_MAX);
    rl_gc_destroy(m);
}

TEST(gc_the_beam_position_counts_lines_and_half_lines_of_the_frame)
{
    rl_gc *m = rl_gc_create();
    CHECK(m != NULL);
    const uint64_t hl = RL_GC_VI_HALF_LINE, frame = (uint64_t)RL_GC_VI_FRAME_HALF_LINES * hl;
    rl_gc_write(m, RL_GC_VI_HTR0_LO, 2, 429u);
    /* VCT (0xCC00202C) is 1 + half line / 2; HCT (0xCC00202E) runs 1 .. 2 HLW over the line, so libogc's
     * __getCurrentHalfLine (2 (VCT - 1) + (HCT - 1) / HLW) gives the half line back. */
    const uint64_t lines[] = {0, 1, 2, 524, 525, 1049};
    for (unsigned i = 0; i < 6; i++) {
        rl_gc_set_now(m, 3u * frame + lines[i] * hl + hl / 2u);
        uint32_t vct = rl_gc_read(m, 0xcc00202cu, 2), hct = rl_gc_read(m, 0xcc00202eu, 2);
        CHECK_EQ(vct, 1u + lines[i] / 2u);
        CHECK(hct >= 1u && hct <= 2u * 429u);
        CHECK_EQ(2u * (vct - 1u) + (hct - 1u) / 429u, lines[i]);
    }
    rl_gc_set_now(m, 3u * frame + 7u * hl + hl / 2u);
    CHECK_EQ(rl_gc_read(m, 0xcc00202cu, 4), (1u + 7u / 2u) << 16 | rl_gc_read(m, 0xcc00202eu, 2));
    rl_gc_destroy(m);
}

TEST(gc_libogc_display_interrupts_fire_once_per_field_at_half_lines_525_and_0)
{
    rl_gc *m = rl_gc_create();
    CHECK(m != NULL);
    const uint64_t hl = RL_GC_VI_HALF_LINE;
    rl_gc_write(m, RL_GC_PI_INTMR, 4, RL_GC_PI_VI);
    rl_gc_write(m, RL_GC_VI_HTR0_LO, 2, 429u);
    rl_gc_set_now(m, 1u);
    /* libogc's VIDEO_Init: DI0 VCT 263 HCT 430, DI1 VCT 1 HCT 1. */
    rl_gc_write(m, RL_GC_VI_DI0, 4, 0x10000000u | 263u << 16 | 430u);
    rl_gc_write(m, RL_GC_VI_DI0 + 4u, 4, 0x10000000u | 1u << 16 | 1u);
    uint64_t at[6];
    for (unsigned i = 0; i < 6; i++) {
        uint64_t t = rl_gc_vi_next(m);
        CHECK(t != UINT64_MAX);
        rl_gc_set_now(m, t);
        CHECK(rl_gc_external(m));
        at[i] = t;
        /* The handler acknowledges whichever is raised (__VIRetraceHandler). */
        for (unsigned n = 0; n < 2; n++)
            if (rl_gc_read(m, RL_GC_VI_DI0 + 4u * n, 2) & 0x8000u)
                rl_gc_write(m, RL_GC_VI_DI0 + 4u * n, 2, rl_gc_read(m, RL_GC_VI_DI0 + 4u * n, 2) & 0x7FFFu);
        CHECK(!rl_gc_external(m));
    }
    CHECK_EQ(at[0], 525u * hl);
    for (unsigned i = 1; i < 6; i++)
        CHECK_EQ(at[i] - at[i - 1], RL_GC_VI_FIELD);
    rl_gc_destroy(m);
}

TEST(gc_the_reset_switch_reads_released)
{
    rl_gc *m = rl_gc_create();
    CHECK(m != NULL);
    CHECK_EQ(rl_gc_read(m, RL_GC_PI_INTSR, 4) & RL_GC_PI_RSWST, RL_GC_PI_RSWST);
    CHECK(!rl_gc_external(m));
    rl_gc_destroy(m);
}

typedef struct gx_got {
    uint8_t b[64];
    size_t n;
} gx_got;

static void gx_take(void *user, const uint8_t *bytes, size_t n)
{
    gx_got *g = user;
    for (size_t i = 0; i < n && g->n < sizeof g->b; i++)
        g->b[g->n++] = bytes[i];
}

TEST(gc_the_gather_pipe_passes_stores_to_the_command_stream_in_order)
{
    rl_gc *m = rl_gc_create();
    gx_got g = {{0}, 0};
    CHECK(m != NULL);
    rl_gc_write(m, RL_GC_GATHER_PIPE, 1, 0x61); /* dropped: no sink yet */
    rl_gc_set_gx(m, gx_take, &g);
    rl_gc_write(m, RL_GC_GATHER_PIPE, 1, 0x61);
    rl_gc_write(m, RL_GC_GATHER_PIPE, 2, 0x4500);
    rl_gc_write(m, RL_GC_GATHER_PIPE + 8u, 4, 0x00000102u);
    CHECK_EQ(g.n, 7u);
    CHECK_EQ(g.b[0], 0x61u);
    CHECK_EQ(g.b[1], 0x45u);
    CHECK_EQ(g.b[2], 0x00u);
    CHECK_EQ(g.b[5], 0x01u);
    CHECK_EQ(g.b[6], 0x02u);
    CHECK_EQ(rl_gc_unmapped(m), 0u);
    rl_gc_destroy(m);
}

TEST(gc_direct_gather_matches_bus_stores_at_every_burst_boundary)
{
    rl_gc *m = rl_gc_create(), *ref = rl_gc_create();
    CHECK(m != NULL && ref != NULL);
    for (unsigned i = 0; i < 2; i++) {
        rl_gc *target = i ? m : ref;
        rl_gc_write(target, RL_GC_PI_FIFO_BASE, 4, 0x1000);
        rl_gc_write(target, RL_GC_PI_FIFO_END, 4, 0x1020);
        rl_gc_write(target, RL_GC_PI_FIFO_WP, 4, 0x1000);
    }
    for (unsigned n = 1; n <= 4; n *= 2) {
        for (unsigned i = 0; i < 32; i++) {
            uint32_t value = 0x10203040u + i;
            rl_gc_gather(m, n, value);
            for (unsigned j = 0; j < n; j++)
                rl_gc_write(ref, RL_GC_GATHER_PIPE, 1, (value >> (j * 8)) & 255u);
            CHECK_EQ(rl_gc_read(m, RL_GC_PI_FIFO_WP, 4), rl_gc_read(ref, RL_GC_PI_FIFO_WP, 4));
            CHECK_EQ(memcmp(rl_gc_mem1(m) + 0x1000, rl_gc_mem1(ref) + 0x1000, 64), 0);
            /* Advance by a net 33 bytes so every possible starting offset is covered. */
            for (unsigned j = n; j < 33; j++) {
                rl_gc_write(m, RL_GC_GATHER_PIPE, 1, j);
                rl_gc_write(ref, RL_GC_GATHER_PIPE, 1, j);
            }
        }
    }
    CHECK_EQ(memcmp(rl_gc_mem1(m) + 0x1000, rl_gc_mem1(ref) + 0x1000, 64), 0);
    rl_gc_destroy(ref);
    rl_gc_destroy(m);
}

TEST(gc_an_unlinked_cpu_fifo_takes_the_gather_pipe_into_memory_in_bursts)
{
    rl_gc *m = rl_gc_create();
    gx_got g = {{0}, 0};
    CHECK(m != NULL);
    rl_gc_set_gx(m, gx_take, &g);
    /* libogc's GX_BeginDispList: the PI FIFO is a 64-byte list at 0x1000 and CP_CR's link bit is clear. */
    rl_gc_write(m, RL_GC_PI_FIFO_BASE, 4, 0x1000u);
    rl_gc_write(m, RL_GC_PI_FIFO_END, 4, 0x1020u);
    rl_gc_write(m, RL_GC_PI_FIFO_WP, 4, 0x1000u);
    rl_gc_write(m, 0xCC000002u, 2, 0);
    for (unsigned i = 0; i < 40; i++)
        rl_gc_write(m, RL_GC_GATHER_PIPE, 1, 0x80u + i);
    CHECK_EQ(g.n, 0u); /* the GPU saw nothing */
    CHECK_EQ(rl_gc_read(m, RL_GC_PI_FIFO_WP, 4), 0x1020u); /* one burst of 32 */
    CHECK_EQ(rl_gc_mem1(m)[0x1000], 0x80u);
    CHECK_EQ(rl_gc_mem1(m)[0x101F], 0x9Fu);
    CHECK_EQ(rl_gc_mem1(m)[0x1020], 0u); /* the other 8 bytes wait in the pipe */
    for (unsigned i = 40; i < 64; i++)
        rl_gc_write(m, RL_GC_GATHER_PIPE, 1, 0x80u + i);
    CHECK_EQ(rl_gc_mem1(m)[0x1020], 0xA0u);
    /* The block at the FIFO's end wrapped the pointer to the base, with the wrap bit. */
    CHECK_EQ(rl_gc_read(m, RL_GC_PI_FIFO_WP, 4), 0x20001000u);
    /* Linking with reads disabled cannot forward a partial burst. */
    rl_gc_write(m, 0xCC000002u, 2, 0x10);
    rl_gc_write(m, RL_GC_GATHER_PIPE, 1, 0x61);
    CHECK_EQ(g.n, 0u);
    rl_gc_destroy(m);
}

typedef struct cp_seen {
    gx_got stream;
    unsigned bursts, finishes;
} cp_seen;

static void cp_take(void *user, const uint8_t *bytes, size_t n)
{
    cp_seen *seen = user;
    gx_take(&seen->stream, bytes, n);
    seen->bursts++;
    if (n >= 5 && bytes[0] == 0x61 && get(bytes + 1) == 0x45000002)
        seen->finishes++;
}

TEST(gc_cp_fifo_wrap_breakpoint_and_watermark_interrupts)
{
    rl_gc *m = rl_gc_create();
    cp_seen seen = {0};
    CHECK(m != NULL);
    rl_gc_set_gx(m, cp_take, &seen);
    const uint32_t cp = 0xCC000000u, irq = 1u << 11;
    CHECK_EQ(rl_gc_read(m, cp, 2), 12u);
    /* The linked pipe must not use the pre-setup direct callback. */
    rl_gc_write(m, cp + 2, 2, 0x10);
    rl_gc_write(m, RL_GC_GATHER_PIPE, 1, 0x61);
    CHECK_EQ(seen.bursts, 0u);
    /* A three-burst FIFO crossing a 64 KiB boundary, starting at its last burst. */
    rl_gc_write(m, RL_GC_PI_FIFO_BASE, 4, 0xFFE0);
    rl_gc_write(m, RL_GC_PI_FIFO_END, 4, 0x10020);
    rl_gc_write(m, RL_GC_PI_FIFO_WP, 4, 0x10020);
    rl_gc_write(m, cp + 0x20, 2, 0xFFFF);
    rl_gc_write(m, cp + 0x24, 2, 32);
    rl_gc_write(m, cp + 0x26, 2, 0xFC01);
    CHECK_EQ(rl_gc_read(m, cp + 0x20, 2), 0xFFE0u);
    CHECK_EQ(rl_gc_read(m, cp + 0x26, 2), 1u);
    rl_gc_write(m, cp + 0x28, 2, 32);
    rl_gc_write(m, cp + 0x2C, 2, 32);
    rl_gc_write(m, cp + 0x34, 2, 32);
    rl_gc_write(m, cp + 0x36, 2, 1);
    rl_gc_write(m, cp + 0x38, 2, 32);
    rl_gc_write(m, cp + 0x3A, 2, 1);
    rl_gc_write(m, cp + 0x3C, 2, 0xFFE0);
    rl_gc_write(m, cp + 2, 2, 0x14); /* Link and overflow IRQ, reads off. */
    for (unsigned i = 0; i < 8; i++)
        rl_gc_write(m, RL_GC_GATHER_PIPE, 4, 0);
    CHECK_EQ(rl_gc_read(m, cp, 2), 8u); /* Neither threshold at equality. */
    CHECK_EQ(rl_gc_read(m, cp + 0x34, 2), 0xFFE0u);
    CHECK_EQ(rl_gc_read(m, cp + 0x36, 2), 0u);
    CHECK_EQ(rl_gc_read(m, RL_GC_PI_FIFO_WP, 4), 0x2000FFE0u);
    rl_gc_write(m, RL_GC_GATHER_PIPE, 4, 0x61450000);
    rl_gc_write(m, RL_GC_GATHER_PIPE, 4, 0x02000000);
    for (unsigned i = 0; i < 6; i++)
        rl_gc_write(m, RL_GC_GATHER_PIPE, 4, 0);
    CHECK_EQ(seen.stream.n, 0u);
    CHECK_EQ(rl_gc_read(m, cp + 0x30, 2), 64u);
    CHECK_EQ(rl_gc_read(m, cp, 2), 9u);
    CHECK_EQ(rl_gc_read(m, RL_GC_PI_INTSR, 4) & irq, 0u);
    /* Hold the first burst: only the overflow interrupt is enabled. */
    rl_gc_write(m, cp + 0x3C, 2, 32);
    rl_gc_write(m, cp + 0x3E, 2, 1);
    rl_gc_write(m, cp + 2, 2, 0x17);
    CHECK_EQ(rl_gc_read(m, RL_GC_PI_INTSR, 4) & irq, irq);
    rl_gc_write(m, cp + 4, 2, 1);
    CHECK_EQ(rl_gc_read(m, RL_GC_PI_INTSR, 4) & irq, 0u);
    CHECK_EQ(seen.bursts, 0u);
    rl_gc_write(m, cp + 2, 2, 0x10);
    rl_gc_write(m, cp + 0x3C, 2, 0xFFE0);
    rl_gc_write(m, cp + 0x3E, 2, 0);
    rl_gc_write(m, cp + 2, 2, 0x13); /* Read until the next breakpoint, IRQ masked. */
    CHECK_EQ(seen.stream.n, 32u);
    CHECK_EQ(seen.finishes, 0u);
    CHECK_EQ(rl_gc_read(m, cp + 0x38, 2), 0xFFE0u);
    CHECK_EQ(rl_gc_read(m, cp + 0x3A, 2), 0u);
    CHECK_EQ(rl_gc_read(m, cp + 0x30, 2), 32u);
    CHECK_EQ(rl_gc_read(m, cp, 2), 0x18u);
    CHECK_EQ(rl_gc_read(m, RL_GC_PI_INTSR, 4) & irq, 0u);
    rl_gc_write(m, cp + 2, 2, 0x33);
    CHECK_EQ(rl_gc_read(m, RL_GC_PI_INTSR, 4) & irq, irq);
    CHECK(!rl_gc_external(m));
    rl_gc_write(m, RL_GC_PI_INTMR, 4, irq);
    CHECK(rl_gc_external(m));
    rl_gc_write(m, cp + 2, 2, 0x19); /* Resume, low-water interrupt. */
    CHECK_EQ(seen.stream.n, 64u);
    CHECK_EQ(seen.bursts, 2u);
    CHECK_EQ(seen.finishes, 1u);
    uint8_t expected[64] = {[32] = 0x61, [33] = 0x45, [36] = 2};
    CHECK_EQ(memcmp(seen.stream.b, expected, sizeof expected), 0);
    CHECK_EQ(rl_gc_read(m, cp + 0x30, 2), 0u);
    CHECK_EQ(rl_gc_read(m, cp + 0x38, 2), 0u);
    CHECK_EQ(rl_gc_read(m, cp + 0x3A, 2), 1u);
    CHECK_EQ(rl_gc_read(m, cp, 2), 14u);
    CHECK(rl_gc_external(m));
    rl_gc_write(m, cp + 4, 2, 1);
    CHECK(rl_gc_external(m));
    rl_gc_write(m, cp + 4, 2, 2);
    CHECK(!rl_gc_external(m));
    CHECK_EQ(rl_gc_read(m, cp, 2), 12u);
    CHECK_EQ(rl_gc_unmapped(m), 0u);
    rl_gc_destroy(m);
}

TEST(gc_pe_token_is_read_only_and_the_pi_mask_gates_the_external_line)
{
    rl_gc *m = rl_gc_create();
    CHECK(m != NULL);
    rl_gc_write(m, RL_GC_PE_CTRL, 2, 3);
    rl_gc_pe_token(m, 0xABCD, false);
    rl_gc_write(m, RL_GC_PE_TOKEN, 2, 0);
    CHECK_EQ(rl_gc_read(m, RL_GC_PE_TOKEN, 2), 0xABCD);
    CHECK_EQ(rl_gc_read(m, RL_GC_PI_INTSR, 4) & RL_GC_PI_PE_TOKEN, 0);
    rl_gc_pe_token(m, 0xABCD, true);
    CHECK(!rl_gc_external(m));
    rl_gc_write(m, RL_GC_PI_INTMR, 4, RL_GC_PI_PE_TOKEN);
    CHECK(rl_gc_external(m));
    rl_gc_pe_token(m, 0x1234, false);
    CHECK_EQ(rl_gc_read(m, RL_GC_PE_TOKEN, 1), 0x12);
    CHECK_EQ(rl_gc_read(m, RL_GC_PE_TOKEN + 1, 1), 0x34);
    CHECK(rl_gc_external(m));
    rl_gc_write(m, RL_GC_PE_CTRL, 2, 7);
    CHECK(!rl_gc_external(m));
    rl_gc_destroy(m);
}

TEST(gc_a_pe_finish_raises_pi_bit_10_when_enabled_until_written_clear)
{
    rl_gc *m = rl_gc_create();
    CHECK(m != NULL);
    rl_gc_write(m, RL_GC_PI_INTMR, 4, RL_GC_PI_PE_FINISH);
    rl_gc_pe_finish(m);
    CHECK(!rl_gc_external(m)); /* the finish interrupt is not enabled in PE_CTRL */
    CHECK_EQ(rl_gc_read(m, RL_GC_PE_CTRL, 2) & 8u, 0u); /* acknowledgements are write only */
    rl_gc_write(m, RL_GC_PE_CTRL, 2, 2u);
    CHECK(rl_gc_external(m));
    CHECK_EQ(rl_gc_read(m, RL_GC_PI_INTSR, 4) & RL_GC_PI_PE_FINISH, RL_GC_PI_PE_FINISH);
    rl_gc_write(m, RL_GC_PE_CTRL, 2, 2u | 8u); /* a 1 in the status bit clears it */
    CHECK(!rl_gc_external(m));
    CHECK_EQ(rl_gc_read(m, RL_GC_PE_CTRL, 2), 2u);
    rl_gc_destroy(m);
}
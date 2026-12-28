/**
 * @file vdp_test.c
 * @brief The VDP: line and frame lengths in H32, H40 and PAL, the
 * registers and command words, VRAM, CRAM and VSRAM through the ports,
 * the status flags, the H/V counter, the V, H and external interrupts and
 * their positions, the Z80 interrupt line, DMA fill, copy and 68000 load
 * with the 68000 held off the bus, the FIFO wait, and the picture: a
 * plane, scrolling, the window, sprites with priority, the line limit and
 * masking, and shadow/highlight. Expected values follow ares md/vdp.
 */
#include "runner.h"
#include "vdp.h"
#include "run/genesismain.h"

#include <string.h>

static md_vdp v;
static uint64_t now;
static int frames;
static uint64_t frame_prev, frame_cur;
static uint32_t irq_level_seen;
static uint16_t irq_hv;
static int z80_rises, z80_falls;
static uint16_t src_words[0x8000];
static uint32_t dma_first_addr;
static int dma_reads;

static void on_frame(void *u)
{
    (void)u;
    frame_prev = frame_cur;
    frame_cur = v.clock;
    frames++;
}

static void on_irq(void *u, uint32_t level)
{
    (void)u;
    if (level && !irq_level_seen) {
        irq_hv = md_vdp_hv(&v);
    }
    irq_level_seen = level ? level : irq_level_seen;
}

static void on_z80(void *u, bool line)
{
    (void)u;
    if (line)
        z80_rises++;
    else
        z80_falls++;
}

static uint16_t dma_read(void *u, uint64_t at, uint32_t addr)
{
    (void)u;
    (void)at;
    if (!dma_reads)
        dma_first_addr = addr;
    dma_reads++;
    return src_words[(addr >> 1) & 0x7FFFu];
}

static void boot(bool pal)
{
    memset(&v, 0, sizeof v);
    v.on_frame = on_frame;
    v.on_irq = on_irq;
    v.on_z80_int = on_z80;
    v.dma_read = dma_read;
    md_vdp_reset(&v, pal);
    now = 0;
    frames = 0;
    irq_level_seen = 0;
    z80_rises = z80_falls = 0;
    dma_reads = 0;
}

static void reg(unsigned r, uint8_t value) { md_vdp_write(&v, &now, 4, (uint16_t)(0x8000u | r << 8 | value)); }

static void cmd(uint32_t code)
{
    md_vdp_write(&v, &now, 4, (uint16_t)(code >> 16));
    md_vdp_write(&v, &now, 4, (uint16_t)code);
}

static uint32_t vram_w(uint32_t a) { return 0x40000000u | (a & 0x3FFFu) << 16 | (a >> 14); }
static uint32_t vram_r(uint32_t a) { return (a & 0x3FFFu) << 16 | (a >> 14); }
static uint32_t cram_w(uint32_t a) { return 0xC0000000u | (a & 0x7Fu) << 16; }
static uint32_t vsram_w(uint32_t a) { return 0x40000010u | (a & 0x7Fu) << 16; }

static void data(uint16_t d) { md_vdp_write(&v, &now, 0, d); }
static uint16_t rd(void) { return md_vdp_read(&v, &now, 0, 0); }
static uint16_t stat(void) { return md_vdp_read(&v, &now, 4, 0); }

static void run_to(uint64_t t)
{
    if (t > now)
        now = t;
    md_vdp_run(&v, now);
}

static void run_frames(int n)
{
    int want = frames + n;
    while (frames < want)
        run_to(now + MD_VDP_LINE_MCLK);
}

static void mode5(bool wide, bool display)
{
    reg(0, 0x04);
    reg(1, (uint8_t)(0x04 | (display ? 0x40 : 0)));
    reg(12, wide ? 0x81 : 0x00);
    reg(15, 2);
}

static void settle(void)
{
    run_frames(2);
}

TEST(md_vdp_lines_are_3420_master_clocks_and_frames_262_or_313_lines)
{
    boot(false);
    mode5(true, false);
    settle();
    run_frames(2);
    CHECK_EQ(frame_cur - frame_prev, 262u * MD_VDP_LINE_MCLK);
    boot(false);
    mode5(false, false);
    settle();
    run_frames(2);
    CHECK_EQ(frame_cur - frame_prev, 262u * MD_VDP_LINE_MCLK);
    boot(true);
    mode5(true, false);
    settle();
    run_frames(2);
    CHECK_EQ(frame_cur - frame_prev, 313u * MD_VDP_LINE_MCLK);
    reg(1, 0x0C);
    run_frames(3);
    CHECK_EQ(frame_cur - frame_prev, 313u * MD_VDP_LINE_MCLK);
    boot(false);
    reg(1, 0x0C);
    reg(12, 0x81);
    run_frames(3);
    CHECK_EQ(frame_cur - frame_prev, 512u * MD_VDP_LINE_MCLK);
}

TEST(md_vdp_vram_cram_vsram_go_through_the_command_words)
{
    boot(false);
    mode5(true, false);
    cmd(vram_w(0x1234));
    data(0xABCD);
    data(0x1357);
    run_to(now + 2000);
    CHECK_EQ(v.vram[0x1234 >> 1], 0xABCD);
    CHECK_EQ(v.vram[0x1236 >> 1], 0x1357);
    cmd(vram_r(0x1234));
    CHECK_EQ(rd(), 0xABCD);
    CHECK_EQ(rd(), 0x1357);
    cmd(vram_w(0x1235));
    data(0x1122);
    run_to(now + 2000);
    CHECK_EQ(v.vram[0x1234 >> 1], 0x2211);
    CHECK_EQ(v.vram[0x1236 >> 1], 0x1357);
    cmd(cram_w(0x02));
    data(0x0E4A);
    run_to(now + 2000);
    CHECK_EQ(v.cram[1], 0x1D5);
    cmd(0x00000020u | 0x02u << 16);
    CHECK_EQ(rd() & 0x0EEE, 0x0E4A & 0x0EEE);
    cmd(vsram_w(0x04));
    data(0xFFFF);
    data(0x0123);
    run_to(now + 2000);
    CHECK_EQ(v.vsram[2], 0x7FF);
    CHECK_EQ(v.vsram[3], 0x123);
    cmd(0x00000010u | 0x06u << 16);
    CHECK_EQ(rd() & 0x7FF, 0x123);
}

TEST(md_vdp_registers_decode_and_mode4_hides_the_upper_registers)
{
    boot(false);
    reg(1, 0x00);
    reg(0x0F, 0x02);
    CHECK_EQ(v.cmd.increment, 0);
    reg(1, 0x04);
    reg(0x0F, 0x02);
    CHECK_EQ(v.cmd.increment, 2);
    reg(2, 0x38);
    CHECK_EQ(v.a.nametable, 0xE000 >> 1);
    reg(4, 0x07);
    CHECK_EQ(v.b.nametable, 0xE000 >> 1);
    reg(3, 0x3E);
    CHECK_EQ(v.window.nametable, 0xF800 >> 1);
    reg(5, 0x7F);
    CHECK_EQ(v.spr.nametable, 0xFE00 >> 1);
    reg(0x0D, 0x3F);
    CHECK_EQ(v.layers.hscroll_address, 0xFC00 >> 1);
    reg(0x10, 0x31);
    CHECK_EQ(v.layers.width, 1);
    CHECK_EQ(v.layers.height, 3);
    reg(0x11, 0x85);
    CHECK_EQ(v.window.hoffset, 80);
    CHECK(v.window.hdir);
    reg(0x12, 0x0A);
    CHECK_EQ(v.window.voffset, 80);
    reg(0x13, 0x34);
    reg(0x14, 0x12);
    reg(0x15, 0x56);
    reg(0x16, 0x34);
    reg(0x17, 0x92);
    CHECK_EQ(v.dma.length, 0x1234);
    CHECK_EQ(v.dma.source, 0x123456u);
    CHECK_EQ(v.dma.mode, 2);
    reg(7, 0x2B);
    CHECK_EQ(v.io.background, 0x2B);
    reg(0x0B, 0x0F);
    CHECK_EQ(v.layers.hscroll_mode, 3);
    CHECK(v.layers.vscroll_mode);
    CHECK(v.irq.ext_enable);
}

TEST(md_vdp_status_reports_vblank_fifo_and_pal)
{
    boot(true);
    mode5(true, true);
    settle();
    CHECK_EQ(stat() & 1, 1);
    while (v.st.vcounter != 100)
        run_to(now + 16);
    uint16_t s = stat();
    CHECK_EQ(s & 0x8, 0);
    CHECK_EQ(s & 0x200, 0x200);
    cmd(vram_w(0));
    for (int i = 0; i < 4; i++)
        data((uint16_t)i);
    CHECK_EQ(stat() & 0x100, 0x100);
    CHECK_EQ(stat() & 0x200, 0);
    uint64_t before = now;
    data(4);
    CHECK(now > before);
    while (v.st.vcounter != 0xE5)
        run_to(now + 16);
    run_to(now + MD_VDP_LINE_MCLK);
    CHECK_EQ(stat() & 0x8, 0x8);
    reg(1, 0x04);
    while (v.st.vcounter != 100)
        run_to(now + 16);
    run_to(now + MD_VDP_LINE_MCLK);
    CHECK_EQ(stat() & 0x8, 0x8);
}

TEST(md_vdp_hv_counter_runs_with_the_slots_and_jumps)
{
    boot(false);
    mode5(true, false);
    settle();
    while (v.st.vcounter != 10 || v.tick != 0)
        run_to(v.next_end);
    uint64_t l = v.clock;
    run_to(l + 16 * 5);
    CHECK_EQ(md_vdp_hv(&v), 0x0A05);
    run_to(l + 16 * 0xB6);
    CHECK_EQ(md_vdp_hv(&v) & 0xFF, 0xE4);
    boot(false);
    mode5(false, false);
    settle();
    while (v.st.vcounter != 0xEA || v.tick != 0)
        run_to(v.next_end);
    l = v.clock;
    run_to(l + 20 * 0x94);
    CHECK_EQ(md_vdp_hv(&v), 0xE5E9);
    reg(0, 0x06);
    uint16_t held = md_vdp_hv(&v);
    run_to(now + 5000);
    CHECK_EQ(md_vdp_hv(&v), held);
    reg(0, 0x04);
    CHECK(md_vdp_hv(&v) != held);
}

TEST(md_vdp_vint_rises_at_hcounter_3_of_line_224_and_acks)
{
    boot(false);
    mode5(true, true);
    settle();
    reg(1, 0x64);
    md_vdp_ack(&v, 6);
    irq_level_seen = 0;
    int guard = 0;
    while (!irq_level_seen && guard++ < 100000)
        run_to(md_vdp_next_event(&v));
    CHECK_EQ(irq_level_seen, 6u);
    CHECK_EQ(irq_hv, 0xE003);
    CHECK_EQ(md_vdp_irq_level(&v), 6u);
    CHECK_EQ(stat() & 0x80, 0x80);
    md_vdp_ack(&v, 6);
    CHECK_EQ(md_vdp_irq_level(&v), 0u);
    CHECK_EQ(stat() & 0x80, 0);
}

TEST(md_vdp_hint_counts_lines_and_rises_after_the_vtick)
{
    boot(false);
    mode5(true, true);
    reg(0x0A, 3);
    settle();
    reg(0, 0x14);
    md_vdp_ack(&v, 4);
    irq_level_seen = 0;
    while (!irq_level_seen)
        run_to(md_vdp_next_event(&v));
    CHECK_EQ(irq_level_seen, 4u);
    CHECK_EQ(irq_hv & 0xFF, 0xA8);
    CHECK_EQ((irq_hv >> 8) % 4, 3);
    uint16_t first = irq_hv;
    md_vdp_ack(&v, 4);
    irq_level_seen = 0;
    while (!irq_level_seen)
        run_to(md_vdp_next_event(&v));
    CHECK_EQ(irq_hv, (uint16_t)(first + 0x0400));
}

TEST(md_vdp_external_interrupt_is_level_2_and_z80_int_lasts_one_line)
{
    boot(false);
    mode5(true, true);
    reg(0x0B, 0x08);
    settle();
    md_vdp_external(&v, true);
    run_to(now + 400);
    CHECK_EQ(md_vdp_irq_level(&v), 2u);
    md_vdp_ack(&v, 2);
    CHECK_EQ(md_vdp_irq_level(&v), 0u);
    int r = z80_rises;
    run_frames(1);
    CHECK_EQ(z80_rises, r + 1);
}

TEST(md_vdp_nested_interrupt_priorities_and_vblank_dma_queue)
{
    boot(false);
    mode5(true, true);
    reg(0, 0x14);
    reg(1, 0x74);
    reg(11, 8);
    settle();
    md_vdp_external(&v, true);
    run_to(now + 400);
    CHECK(v.st.vblank);
    CHECK_EQ(md_vdp_irq_level(&v), 6);
    md_vdp_ack(&v, 6);
    CHECK_EQ(md_vdp_irq_level(&v), 4);
    md_vdp_ack(&v, 4);
    CHECK_EQ(md_vdp_irq_level(&v), 2);
    md_vdp_ack(&v, 2);
    CHECK_EQ(md_vdp_irq_level(&v), 0);
    static const unsigned dest[] = {0x3000, 0x1800, 0x3002};
    for (unsigned i = 0; i < 3; i++) {
        src_words[2 * i] = (uint16_t)(0xAB00 + i);
        src_words[2 * i + 1] = (uint16_t)(0xCD00 + i);
        reg(19, 2);
        reg(20, 0);
        reg(21, (uint8_t)(2 * i));
        reg(22, 0);
        reg(23, 0);
        cmd(vram_w(dest[i]) | 0x80u);
    }
    run_to(now + 500);
    CHECK(v.st.vblank);
    CHECK_EQ(v.vram[0x1800], 0xAB00);
    CHECK_EQ(v.vram[0x1801], 0xAB02);
    CHECK_EQ(v.vram[0x1802], 0xCD02);
    CHECK_EQ(v.vram[0xC00], 0xAB01);
    CHECK_EQ(v.vram[0xC01], 0xCD01);
}

TEST(md_vdp_128k_maps_byte_dma_and_keeps_both_bytes_in_sprite_cache)
{
    boot(false);
    mode5(true, false);
    settle();
    reg(1, 0x94);
    reg(5, 0x80);
    reg(15, 2);
    cmd(vram_w(0x10001));
    data(0x0134);
    data(0x0D56);
    run_to(now + 400);
    CHECK_EQ(v.vram[0x4000], 0x5634);
    CHECK_EQ(v.spr.cache[0].y, 0x134);
    CHECK_EQ(v.spr.cache[0].width, 3);
    CHECK_EQ(v.spr.cache[0].height, 1);
    CHECK_EQ(v.spr.cache[0].link, 0x56);
    cmd(vram_r(0x10000));
    CHECK_EQ(rd(), 0x3434);
    CHECK_EQ(rd(), 0x5656);
    for (unsigned i = 0; i < 4; i++)
        src_words[i] = (uint16_t)(0xAA11u + i);
    reg(15, 4);
    reg(19, 4);
    reg(20, 0);
    reg(21, 0);
    reg(22, 0);
    reg(23, 0);
    cmd(vram_w(0x3FC) | 0x80u);
    run_to(now + 500);
    reg(1, 4);
    CHECK_EQ(v.vram[0x1FE], 0x11);
    CHECK_EQ(v.vram[1], 0x12);
    CHECK_EQ(v.vram[3], 0x13);
    CHECK_EQ(v.vram[5], 0x14);
}

TEST(md_vdp_dma_fill_writes_the_high_byte_after_the_first_word)
{
    boot(false);
    mode5(true, false);
    reg(1, 0x14);
    reg(15, 1);
    reg(0x13, 8);
    reg(0x14, 0);
    reg(0x17, 0x80);
    cmd(vram_w(0x1000) | 0x80u);
    CHECK_EQ(stat() & 2, 2);
    data(0xAB12);
    run_to(now + 5000);
    CHECK_EQ(stat() & 2, 0);
    CHECK_EQ(v.vram[0x800], 0xAB12);
    for (unsigned a = 0x1002; a <= 0x1007; a++) {
        uint16_t w = v.vram[a >> 1];
        CHECK_EQ((a & 1) ? (w & 0xFF) : (w >> 8), 0xAB);
    }
    CHECK_EQ(v.vram[0x1008 >> 1], 0x00AB);
}

TEST(md_vdp_dma_copy_moves_vram_bytes)
{
    boot(false);
    mode5(true, false);
    for (unsigned i = 0; i < 8; i++)
        v.vram[0x100 + i] = (uint16_t)(0x1100 * (i + 1) + i);
    reg(1, 0x14);
    reg(15, 1);
    reg(0x13, 16);
    reg(0x14, 0);
    reg(0x15, 0x00);
    reg(0x16, 0x02);
    reg(0x17, 0xC0);
    cmd(vram_w(0x0400) | 0xC0u);
    run_to(now + 20000);
    CHECK_EQ(stat() & 2, 0);
    for (unsigned i = 0; i < 8; i++)
        CHECK_EQ(v.vram[0x200 + i], v.vram[0x100 + i]);
}

TEST(md_vdp_68k_dma_loads_vram_and_holds_the_68000)
{
    boot(false);
    mode5(true, false);
    settle();
    for (unsigned i = 0; i < 0x100; i++)
        src_words[(0x2000u >> 1) + i] = (uint16_t)(0xC000 + i);
    reg(1, 0x14);
    reg(15, 2);
    reg(0x13, 0x80);
    reg(0x14, 0);
    reg(0x15, 0x00);
    reg(0x16, 0x10);
    reg(0x17, 0x00);
    uint64_t before = now;
    cmd(vram_w(0x3000) | 0x80u);
    CHECK(!md_vdp_dma_busy(&v));
    CHECK_EQ(dma_first_addr, 0x2000u);
    CHECK_EQ(dma_reads, 0x80);
    CHECK(now - before >= 0x80u * 16u);
    CHECK(now - before < 0x80u * 16u * 3u);
    run_to(now + 2000);
    for (unsigned i = 0; i < 0x80; i++)
        CHECK_EQ(v.vram[(0x3000u >> 1) + i], 0xC000 + i);
    reg(1, 0x54);
    while (v.st.vcounter != 50)
        run_to(now + 16);
    reg(0x13, 0x40);
    reg(0x16, 0x10);
    before = now;
    cmd(vram_w(0x3000) | 0x80u);
    CHECK(now - before > 0x40u * MD_VDP_LINE_MCLK / 20u);
}

static void tile(unsigned index, uint8_t color)
{
    for (unsigned r = 0; r < 16; r++)
        v.vram[index * 16 + r] = (uint16_t)(color * 0x1111u);
}

static void tile_row(unsigned index, unsigned row, uint32_t pixels)
{
    v.vram[index * 16 + row * 2] = (uint16_t)(pixels >> 16);
    v.vram[index * 16 + row * 2 + 1] = (uint16_t)pixels;
}

static uint16_t px(unsigned x, unsigned y) { return v.pixels[y * MD_VDP_W + x]; }

static bool setup_pal;

static void picture_setup(bool wide)
{
    boot(setup_pal);
    reg(0, 0x04);
    reg(1, 0x04);
    reg(12, wide ? 0x81 : 0x00);
    reg(15, 2);
    reg(2, 0x30);
    reg(4, 0x07);
    reg(3, 0x34);
    reg(5, 0x7C);
    reg(0x0D, 0x3F);
    reg(0x10, 0x01);
    reg(7, 0x00);
    v.cram[0] = 0x000;
    v.cram[1] = 0x007;
    v.cram[2] = 0x038;
    v.cram[17] = 0x1C0;
    v.cram[18] = 0x1FF;
    tile(1, 1);
    tile(2, 2);
}

static void show(void)
{
    reg(1, 0x44);
    run_frames(3);
}

static void map_a(unsigned x, unsigned y, uint16_t entry) { v.vram[(0xC000u >> 1) + y * 64 + x] = entry; }
static void map_b(unsigned x, unsigned y, uint16_t entry) { v.vram[(0xE000u >> 1) + y * 64 + x] = entry; }

static void sprite(unsigned i, unsigned x, unsigned y, unsigned size, uint16_t entry, unsigned link)
{
    uint16_t *s = &v.vram[0x7C00u + i * 4];
    s[0] = (uint16_t)y;
    s[1] = (uint16_t)(size << 8 | link);
    s[2] = entry;
    s[3] = (uint16_t)x;
    v.spr.cache[i].y = (uint16_t)y;
    v.spr.cache[i].link = (uint8_t)link;
    v.spr.cache[i].height = size & 3u;
    v.spr.cache[i].width = (size >> 2) & 3u;
}

TEST(md_vdp_plane_a_tile_draws_and_backdrop_elsewhere)
{
    picture_setup(true);
    map_a(0, 0, 1);
    map_a(39, 27, 1);
    show();
    CHECK_EQ(v.row_width[0], 320);
    CHECK_EQ(px(0, 0), 1u << 9 | 0x007);
    CHECK_EQ(px(7, 7), 1u << 9 | 0x007);
    CHECK_EQ(px(8, 0), 1u << 11 | 1u << 9 | 0x000);
    CHECK_EQ(px(319, 223), 1u << 9 | 0x007);
    CHECK_EQ(md_vdp_rgb(px(0, 0)), 0xFF0000u);
    CHECK_EQ(v.height, 224u);
}

static bool external_pixel(void *opaque, uint32_t x, uint32_t y, uint32_t *rgb)
{
    unsigned *first_line_pixels = opaque;
    if (y != 0)
        return false;
    (*first_line_pixels)++;
    *rgb = 0x1382ef;
    return x != 9;
}

static void check_underlay(bool h40)
{
    static uint8_t rgb[MD_VDP_W * MD_VDP_H * 3];
    picture_setup(h40);
    v.cram[0] = 7;
    map_a(0, 0, 1);
    show();
    md_picture(&v, rgb);
    CHECK_EQ(rgb[0], 255);
    CHECK_EQ(rgb[8 * 3], 255);
    CHECK_EQ(rgb[8 * 3 + 2], 0);
    unsigned pixels = 0;
    const md_vdp_underlay device = {.opaque = &pixels, .pixel = external_pixel};
    v.underlay = &device;
    md_picture(&v, rgb);
    CHECK_EQ(rgb[0], 255);
    CHECK_EQ(rgb[8 * 3], 0x13);
    CHECK_EQ(rgb[8 * 3 + 1], 0x82);
    CHECK_EQ(rgb[8 * 3 + 2], 0xef);
    CHECK_EQ(rgb[9 * 3], 255);
    CHECK_EQ(rgb[9 * 3 + 2], 0);
    CHECK_EQ(pixels, h40 ? 312 : 248);
    v.underlay = NULL;
}

TEST(md_vdp_cartridge_underlay_uses_backdrop_signal_not_rgb)
{
    check_underlay(false);
    check_underlay(true);
}

static void check_mode4_underlay(bool left_blank, bool display)
{
    static uint8_t rgb[MD_VDP_W * MD_VDP_H * 3];
    boot(false);
    mode5(false, false);
    reg(0, left_blank ? 0x24 : 0x04);
    reg(1, display ? 0x40 : 0x00);
    run_frames(3);
    CHECK_EQ(v.height, 192);
    CHECK_EQ(v.row_width[0], 256);
    md_picture(&v, rgb);
    CHECK_EQ(rgb[0], 0);
    CHECK_EQ(rgb[9 * 3], 0);
    unsigned calls = 0;
    const md_vdp_underlay device = {.opaque = &calls, .pixel = external_pixel};
    v.underlay = &device;
    md_picture(&v, rgb);
    v.underlay = NULL;
    CHECK_EQ(calls, display ? 8 : 256);
    CHECK_EQ(rgb[0], 0x13);
    CHECK_EQ(rgb[1], 0x82);
    CHECK_EQ(rgb[2], 0xef);
    CHECK_EQ(rgb[8 * 3], display ? 0 : 0x13);
    CHECK_EQ(rgb[9 * 3], 0);
    CHECK_EQ(rgb[256 * 3], 0);
}

TEST(md_vdp_mode4_left_blank_uses_cartridge_underlay)
{
    check_mode4_underlay(true, true);
}

TEST(md_vdp_mode4_display_disabled_uses_cartridge_underlay)
{
    check_mode4_underlay(false, false);
}

TEST(md_vdp_h32_plane_and_hscroll_and_vscroll)
{
    picture_setup(false);
    map_a(0, 0, 1);
    show();
    CHECK_EQ(v.row_width[5], 256);
    CHECK_EQ(px(300, 5), 1u << 11 | 1u << 9 | 0x000);
    CHECK_EQ(px(7, 5), 1u << 9 | 0x007);
    CHECK_EQ(px(8, 5) >> 11, 1);
    v.vram[0x7E00u] = 3;
    run_frames(1);
    CHECK_EQ(px(2, 5) >> 11, 1);
    CHECK_EQ(px(3, 5), 1u << 9 | 0x007);
    CHECK_EQ(px(10, 5), 1u << 9 | 0x007);
    CHECK_EQ(px(11, 5) >> 11, 1);
    v.vsram[0] = 2;
    run_frames(1);
    CHECK_EQ(px(3, 5), 1u << 9 | 0x007);
    CHECK_EQ(px(3, 6) >> 11, 1);
}

TEST(md_vdp_plane_priority_and_flip_bits)
{
    picture_setup(true);
    map_a(0, 0, 1);
    map_b(0, 0, 0x8000 | 2);
    map_b(1, 0, 2);
    tile(3, 0);
    tile_row(3, 0, 0x10000000u);
    map_a(2, 0, 0x0800 | 3);
    map_a(3, 0, 0x1000 | 3);
    show();
    CHECK_EQ(px(0, 0), 1u << 9 | 0x038);
    CHECK_EQ(px(8, 0), 1u << 9 | 0x038);
    CHECK_EQ(px(23, 0), 1u << 9 | 0x007);
    CHECK_EQ(px(16, 0) >> 11, 1);
    CHECK_EQ(px(24, 7), 1u << 9 | 0x007);
    CHECK_EQ(px(24, 0) >> 11, 1);
}

TEST(md_vdp_window_replaces_plane_a_left_of_the_division)
{
    picture_setup(true);
    reg(0x11, 0x02);
    for (unsigned x = 0; x < 40; x++)
        map_a(x, 1, 1);
    v.vram[0x6800u + 64 * 1 + 0] = 2;
    v.vram[0x6800u + 64 * 1 + 4] = 2;
    show();
    CHECK_EQ(px(0, 8), 1u << 9 | 0x038);
    CHECK_EQ(px(8, 8) >> 11, 1);
    CHECK_EQ(px(31, 8) >> 11, 1);
    CHECK_EQ(px(32, 8), 1u << 9 | 0x007);
}

TEST(md_vdp_left_column_blank_shows_the_backdrop)
{
    picture_setup(true);
    reg(7, 0x01);
    map_a(0, 0, 2);
    reg(0, 0x24);
    show();
    CHECK_EQ(px(0, 0), 1u << 11 | 1u << 9 | 0x007);
    CHECK_EQ(px(7, 3), 1u << 11 | 1u << 9 | 0x007);
    reg(0, 0x04);
    run_frames(1);
    CHECK_EQ(px(0, 0), 1u << 9 | 0x038);
}

TEST(md_vdp_sprites_draw_over_low_planes_and_under_high_ones)
{
    picture_setup(true);
    map_a(2, 2, 0x8000 | 2);
    sprite(0, 128 + 10, 128 + 12, 0, 0x2000 | 1, 1);
    sprite(1, 128 + 100, 128 + 20, 0x5, 0x2000 | 2, 0);
    tile(3, 2);
    tile(4, 2);
    tile(5, 2);
    show();
    CHECK_EQ(px(10, 12), 1u << 9 | 0x1C0);
    CHECK_EQ(px(17, 17), 1u << 9 | 0x038);
    CHECK_EQ(px(15, 15), 1u << 9 | 0x1C0);
    CHECK_EQ(px(100, 20), 1u << 9 | 0x1FF);
    CHECK_EQ(px(115, 35), 1u << 9 | 0x1FF);
    CHECK_EQ(px(116, 20) >> 11, 1);
    CHECK_EQ(px(100, 36) >> 11, 1);
}

TEST(md_vdp_sprite_line_limit_drops_the_21st_and_sets_overflow)
{
    picture_setup(true);
    for (unsigned i = 0; i < 21; i++)
        sprite(i, 128 + i * 8, 128 + 40, 0, 0x2000 | 1, i < 20 ? i + 1 : 0);
    show();
    CHECK_EQ(px(19 * 8, 40), 1u << 9 | 0x1C0);
    CHECK_EQ(px(20 * 8, 40) >> 11, 1);
    CHECK_EQ(stat() & 0x40, 0x40);
    CHECK_EQ(stat() & 0x40, 0);
}

TEST(md_vdp_h32_scans_retained_upper_cache_but_maps_low_entries)
{
    picture_setup(true);
    sprite(0, 128, 0, 0, 0, 79);
    sprite(79, 192, 168, 0, 2, 0);
    sprite(15, 152, 136, 0, 0x2001, 0);
    show();
    CHECK_EQ(px(64, 40), 1u << 9 | 0x038);
    reg(12, 0);
    run_frames(2);
    CHECK_EQ(px(24, 40), 1u << 9 | 0x1C0);
    CHECK_EQ(px(64, 40) >> 11, 1);
    CHECK_EQ(px(24, 8) >> 11, 1);
}

TEST(md_vdp_sprite_dot_budget_counts_invisible_tiles_and_splits_a_sprite)
{
    for (unsigned wide = 0; wide < 2; wide++) {
        picture_setup(wide != 0);
        unsigned last = wide ? 10 : 8;
        for (unsigned i = 0; i < last; i++)
            sprite(i, 1, 168, i == 0 ? 8 : 12, 0, i + 1);
        sprite(last, 144, 168, 4, 0x2001, 0);
        show();
        CHECK_EQ(px(23, 40), 1u << 9 | 0x1C0);
        CHECK_EQ(px(24, 40) >> 11, 1);
        CHECK_EQ(stat() & 0x40, 0);
    }
}

TEST(md_vdp_sprite_at_x0_masks_the_lower_sprites_on_its_lines)
{
    picture_setup(true);
    sprite(0, 128 + 5, 128 + 60, 0, 0x2000 | 1, 1);
    sprite(1, 0, 128 + 64, 0, 0x2000 | 1, 2);
    sprite(2, 128 + 50, 128 + 60, 0, 0x2000 | 2, 0);
    show();
    CHECK_EQ(px(50, 62), 1u << 9 | 0x1FF);
    CHECK_EQ(px(50, 64) >> 11, 1);
    CHECK_EQ(px(5, 64), 1u << 9 | 0x1C0);
}

TEST(md_vdp_128k_sprite_pattern_bank_is_independent_of_the_table)
{
    picture_setup(true);
    reg(5, 0x40);
    reg(1, 0x84);
    cmd(vram_w(0x8000));
    data(0x00A8);
    data(0);
    data(1);
    data(0x90);
    cmd(vram_w(0x2020));
    data(0x11);
    data(0x11);
    cmd(vram_w(0x12020));
    data(0x22);
    data(0x22);
    run_to(now + 2000);
    reg(1, 0xC4);
    run_frames(3);
    CHECK_EQ(px(16, 40), 1u << 9 | 7);
    reg(6, 0x20);
    run_frames(2);
    CHECK_EQ(px(16, 40), 1u << 9 | 0x38);
}

TEST(md_vdp_debug_selects_register_with_high_byte_and_mixes_before_cram)
{
    picture_setup(true);
    tile(3, 3);
    tile(4, 5);
    tile(5, 6);
    map_a(0, 0, 3);
    map_b(0, 0, 4);
    sprite(0, 128, 128, 0, 5, 0);
    for (unsigned i = 0; i < 8; i++)
        v.cram[i] = (uint16_t)(100 - i);
    reg(7, 7);
    show();
    md_vdp_write(&v, &now, 0x18, 0x0100);
    md_vdp_write(&v, &now, 0x1C, 0x0040);
    run_frames(2);
    CHECK_EQ(px(0, 0) & 511u, 94);
    md_vdp_write(&v, &now, 0x18, 0x0001);
    static const unsigned index[] = {6, 7, 6, 6, 2, 3, 4, 5};
    for (unsigned i = 0; i < 8; i++) {
        md_vdp_write(&v, &now, 0x1C, (uint16_t)(i << 6));
        run_frames(2);
        CHECK_EQ(px(0, 0) & 511u, 100 - index[i]);
        CHECK_EQ(px(16, 0) & 511u, i < 2 ? 93 : 100);
    }
}

static uint8_t dump_rgb[MD_DUMP_W * MD_DUMP_H * 3];

static uint32_t dump_pixel(unsigned width, unsigned x, unsigned y)
{
    const uint8_t *p = &dump_rgb[3u * (width * y + x)];
    return (uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2];
}

TEST(md_vdp_debug_plane_borders_follow_the_fine_scroll_and_fetch_bus)
{
    for (unsigned wide = 0; wide < 2; wide++) {
        unsigned width = wide ? 320 : 256;
        unsigned left = wide ? 13 : 14;
        picture_setup(wide != 0);
        map_a(62, 0, 1);
        map_a(63, 0, 2);
        map_b(62, 0, 2);
        map_b(63, 0, 1);
        map_a(width / 8 - 1, 0, 2);
        map_b(width / 8 - 1, 0, 1);
        sprite(0, 128, 129, 0, 1, 0);
        v.vram[0xFC00u >> 1] = 12;
        v.vram[(0xFC00u >> 1) + 1] = 2;
        md_vdp_write(&v, &now, 0x1C, 0x140);
        show();
        CHECK_EQ(v.left_border[0][left - 5] & 511u, 0x038);
        CHECK_EQ(v.left_border[0][left - 4] & 511u, 7);
        CHECK_EQ(v.left_border[0][left - 1] & 511u, 7);
        CHECK_EQ(v.right_border[0][11] & 511u, 0x038);
        CHECK_EQ(v.right_border[0][12] & 511u, 7);
        uint32_t w, h;
        md_dump_picture(&v, dump_rgb, &w, &h);
        CHECK_EQ(w, MD_DUMP_W);
        CHECK_EQ(h, v.height + 1);
        CHECK_EQ(dump_pixel(w, 9, 1), 0x00FF00u);
        CHECK_EQ(dump_pixel(w, 13, 1), 0xFF0000u);
        CHECK_EQ(dump_pixel(w, 14, 1), md_vdp_rgb(px(0, 0)));
        CHECK_EQ(dump_pixel(w, 14 + width + 11, 1), 0x00FF00u);
        CHECK_EQ(dump_pixel(w, 14 + width + 12, 1), 0xFF0000u);
        md_vdp_write(&v, &now, 0x1C, 0x1C0);
        run_frames(2);
        CHECK_EQ(v.left_border[0][0] & 511u, 0x038);
        CHECK_EQ(v.left_border[0][left - 1] & 511u, 7);
        CHECK_EQ(v.right_border[0][1] & 511u, 7);
        CHECK_EQ(v.right_border[0][2] & 511u, 0);
        md_dump_picture(&v, dump_rgb, &w, &h);
        CHECK_EQ(dump_pixel(w, 14 - left, 1), 0x00FF00u);
        CHECK_EQ(dump_pixel(w, 14 + width + 1, 1), 0xFF0000u);
        if (!wide)
            CHECK_EQ(px(257, 0), v.right_border[0][1]);
        for (unsigned i = 0; i < 10; i++)
            sprite(i, 128 + i * 8, 129, 12, 8, i == 9 ? 0 : i + 1);
        for (unsigned i = 0; i < 4; i++)
            tile(8 + i, 1 + (i & 1u));
        map_b(width / 8 - 2, 0, 0x2000);
        v.vram[(0xFC00u >> 1) + 1] = 15;
        run_frames(2);
        CHECK_EQ(v.left_border[1][0] & 511u, 0x1C0);
        CHECK_EQ(v.left_border[1][left - 2] & 511u, 0x038);
        CHECK_EQ(v.left_border[1][left - 1] & 511u, 0x038);
        v.vram[0xFC00u >> 1] = 0x100F;
        md_vdp_write(&v, &now, 0x1C, 0x140);
        run_frames(2);
        CHECK_EQ(v.left_border[1][left - 9] & 511u, 7);
        if (wide)
            CHECK_EQ(v.left_border[1][0] & 511u, 0x1FF);
    }
}

TEST(md_vdp_debug_sprite_border_carries_four_bottom_tiles_to_raster_511)
{
    picture_setup(false);
    reg(7, 2);
    for (unsigned i = 0; i < 5; i++)
        sprite(i, 128 + 8 * i, 352, 0, 1, i < 4 ? i + 1 : 0);
    sprite(5, 128, 128, 0, 2, 0);
    md_vdp_write(&v, &now, 0x1C, 0x80);
    show();
    CHECK_EQ(px(256, 1) & 511u, 0);
    CHECK_EQ(px(269, 1) & 511u, 0);
    CHECK_EQ(px(270, 1) & 511u, 0x038);
    CHECK_EQ(v.top_border[0] & 511u, 7);
    CHECK_EQ(v.top_border[31] & 511u, 7);
    CHECK_EQ(v.top_border[32] & 511u, 0);
    uint32_t w, h;
    md_dump_picture(&v, dump_rgb, &w, &h);
    CHECK_EQ(dump_pixel(w, 14 + 31, 0), 0xFF0000u);
    CHECK_EQ(dump_pixel(w, 14 + 32, 0), 0);
    md_vdp_write(&v, &now, 0x1C, 0);
    md_dump_picture(&v, dump_rgb, &w, &h);
    CHECK_EQ(w, MD_VDP_W);
    CHECK_EQ(h, v.height);
    CHECK_EQ(dump_pixel(w, 31, 0), md_vdp_rgb(px(31, 0)));
    CHECK_EQ(px(0, 0) & 511u, 0);
    map_a(0, 31, 2);
    md_vdp_write(&v, &now, 0x1C, 0x140);
    run_frames(2);
    CHECK_EQ(v.top_border[0] & 511u, 0x038);
    sprite(0, 128, 129, 0, 1, 1);
    sprite(1, 136, 129, 0, 2, 0);
    map_a(31, 0, 2);
    v.vram[0xFC00u >> 1] = 4;
    run_frames(2);
    CHECK_EQ(px(256, 0) & 511u, 0x038);
    CHECK_EQ(px(259, 0) & 511u, 0x038);
    CHECK_EQ(px(260, 0) & 511u, 7);
    CHECK_EQ(px(268, 0) & 511u, 0x038);
}

TEST(md_vdp_debug_top_border_restarts_after_zero_x_fetches)
{
    picture_setup(true);
    sprite(0, 0, 352, 12, 1, 1);
    sprite(1, 144, 352, 0, 2, 2);
    sprite(2, 128, 128, 0, 1, 0);
    md_vdp_write(&v, &now, 0x1C, 0xC0);
    show();
    CHECK_EQ(v.top_border[16] & 511u, 0x038);
    CHECK_EQ(px(0, 0) & 511u, 7);
    CHECK_EQ(px(16, 0) & 511u, 0);
    sprite(0, 176, 352, 12, 1, 1);
    run_frames(2);
    CHECK_EQ(v.top_border[16] & 511u, 0);
    CHECK_EQ(v.top_border[48] & 511u, 7);
}

TEST(md_vdp_debug_transparent_sprite_priority_lifts_shadow_only_while_masking)
{
    picture_setup(true);
    reg(12, 0x89);
    map_a(0, 0, 0x2001);
    sprite(0, 128, 128, 0, 0xA000, 0);
    v.cram[16] = 7;
    show();
    CHECK_EQ(px(0, 0), 0x1C0);
    md_vdp_write(&v, &now, 0x1C, 0x80);
    run_frames(2);
    CHECK_EQ(px(0, 0), 1u << 9 | 7);
}

TEST(md_vdp_shadow_glass_uses_transparent_plane_priority_but_sprite_14_stays_lit)
{
    picture_setup(true);
    reg(12, 0x89);
    map_b(0, 0, 1);
    map_b(1, 0, 1);
    map_a(1, 0, 0x8000);
    tile(3, 14);
    v.cram[14] = 7;
    sprite(0, 144, 128, 0, 3, 0);
    show();
    CHECK_EQ(px(0, 0), 7);
    CHECK_EQ(px(8, 0), 1u << 9 | 7);
    CHECK_EQ(px(16, 0), 1u << 9 | 7);
}

TEST(md_vdp_first_frame_reaches_the_ntsc_counter_jump)
{
    boot(false);
    mode5(false, true);
    run_to(224u * MD_VDP_LINE_MCLK);
    CHECK_EQ(frames, 0);
    CHECK_EQ(v.st.vcounter, 224);
    CHECK(v.st.vblank);
    run_to(234u * MD_VDP_LINE_MCLK);
    CHECK_EQ(frames, 1);
    CHECK_EQ(v.last_rows_drawn, 224);
}

TEST(md_vdp_mode4_debug_plane_b_uses_delayed_odd_tile_and_extra_word)
{
    picture_setup(false);
    v.cram[1] = 3;
    v.cram[8] = 32;
    cmd(vram_w(0x3804));
    data(1);
    cmd(vram_w(0x40));
    data(0x0080);
    cmd(vram_w(0x42));
    data(0x4000);
    run_to(now + 1000);
    reg(2, 14);
    reg(5, 0x7E);
    reg(1, 0x40);
    md_vdp_write(&v, &now, 0x1C, 0x1C0);
    run_frames(3);
    CHECK_EQ(px(16, 0) & 511u, 6);
    CHECK_EQ(px(17, 0) & 511u, 0x100);
    CHECK_EQ(px(8, 0) & 511u, 0);
}

TEST(md_vdp_mode4_h40_sprite_can_extend_past_the_32nd_column)
{
    picture_setup(true);
    v.cram[17] = 3;
    cmd(vram_w(0x3E02));
    data(0xD00F);
    cmd(vram_w(0x3F02));
    data(0x01FC);
    cmd(vram_w(0x40));
    data(0x00FF);
    run_to(now + 1000);
    reg(2, 14);
    reg(5, 0x7E);
    reg(1, 0x40);
    run_frames(3);
    CHECK_EQ(v.row_width[16], 320);
    CHECK_EQ(px(252, 16) & 511u, 6);
    CHECK_EQ(px(259, 16) & 511u, 6);
    CHECK_EQ(px(260, 16) & 511u, 0);
}

TEST(md_vdp_mode4_ignores_the_sprite_zoom_bit)
{
    picture_setup(true);
    v.cram[17] = 3;
    v.cram[18] = 4;
    cmd(vram_w(0x3e02));
    data(0xd00f);
    cmd(vram_w(0x3f02));
    data(0x0120);
    cmd(vram_w(0x40));
    data(0x00ff);
    cmd(vram_w(0x48));
    data(0xff00);
    run_to(now + 1000);
    reg(2, 14);
    reg(5, 0x7e);
    reg(1, 0x41);
    run_frames(3);
    CHECK_EQ(px(32, 16) & 511u, 6);
    CHECK_EQ(px(39, 16) & 511u, 6);
    CHECK_EQ(px(40, 16) & 511u, 0);
    CHECK_EQ(px(32, 17) & 511u, 16);
}

TEST(md_vdp_mode4_h40_prefetch_rotates_early_sprites_into_the_extra_columns)
{
    boot(false);
    mode5(true, false);
    v.cram[17] = 3;
    v.cram[18] = 12;
    for (unsigned k = 0; k < 4; k++) {
        cmd(vram_w(0x3E02 + 4 * k));
        data(0x0F0F);
    }
    cmd(vram_w(0x3E12));
    data(0xD0);
    for (unsigned k = 0; k < 8; k++) {
        cmd(vram_w(0x3F02 + 4 * k));
        data((uint16_t)((k == 3 ? 2 : 1) << 8 | (k * 8 + 1)));
    }
    cmd(vram_w(0x40));
    data(0x0080);
    cmd(vram_w(0x80));
    data(0x8000);
    run_to(now + 2000);
    reg(2, 14);
    reg(5, 0x7E);
    reg(1, 0x40);
    run_frames(3);
    CHECK_EQ(px(1, 16) & 511u, 0);
    CHECK_EQ(px(33, 16) & 511u, 6);
    CHECK_EQ(px(265, 16) & 511u, 6);
    CHECK_EQ(px(273, 16) & 511u, 6);
    CHECK_EQ(px(289, 16) & 511u, 48);
    CHECK_EQ(px(313, 16) & 511u, 48);
    CHECK_EQ(px(314, 16) & 511u, 0);
}

TEST(md_vdp_mode4_h40_right_halves_overwrite_the_preceding_raster)
{
    boot(false);
    mode5(true, false);
    v.cram[17] = 3;
    v.cram[18] = 12;
    for (unsigned k = 0; k < 4; k++) {
        cmd(vram_w(0x3E02 + 4 * k));
        data(0x0F0F);
    }
    cmd(vram_w(0x3E12));
    data(0xD0);
    for (unsigned k = 0; k < 8; k++) {
        cmd(vram_w(0x3F02 + 4 * k));
        data((uint16_t)((k + 1) << 8 | k * 8));
    }
    cmd(vram_w(0x40));
    data(0x0008);
    cmd(vram_w(0x80));
    data(0x000c);
    cmd(vram_w(0xc0));
    data(0x0f00);
    run_to(now + 2000);
    reg(2, 14);
    reg(5, 0x7E);
    reg(1, 0x40);
    run_frames(3);
    CHECK_EQ(px(276, 15) & 511u, 0);
    CHECK_EQ(px(277, 15) & 511u, 6);
    CHECK_EQ(px(278, 15) & 511u, 0);
    CHECK_EQ(px(284, 15) & 511u, 0);
    CHECK_EQ(px(285, 15) & 511u, 0);
    CHECK_EQ(px(286, 15) & 511u, 48);
    CHECK_EQ(px(276, 16) & 511u, 0);
    CHECK_EQ(px(277, 16) & 511u, 0);
    CHECK_EQ(px(268, 16) & 511u, 6);
}

TEST(md_vdp_mode4_shares_vram_and_scrolls_planar_tiles)
{
    boot(false);
    mode5(false, false);
    cmd(vram_w(0x3800));
    data(0x0001);
    cmd(vram_w(0x40));
    data(0x0080);
    cmd(vram_w(0x3E02));
    data(0x00D0);
    run_to(now + 1000);
    reg(2, 0x0E);
    reg(5, 0x7E);
    reg(8, 8);
    reg(9, 40);
    reg(1, 0x40);
    cmd(cram_w(2));
    data(0x0F06);
    cmd(vram_r(0x3800));
    CHECK_EQ(rd(), 1);
    run_frames(3);
    CHECK_EQ(v.height, 192);
    CHECK_EQ(px(8, 184) & 511u, 6);
    CHECK_EQ(px(9, 184) & 511u, 0);
    reg(9, 0);
    reg(8, 0);
    run_frames(2);
    CHECK_EQ(px(0, 0) & 511u, 6);
    CHECK_EQ(px(8, 184) & 511u, 0);
    reg(1, 0x94);
    reg(15, 8);
    reg(19, 2);
    reg(20, 0);
    reg(21, 0);
    reg(22, 0);
    reg(23, 0);
    src_words[0] = 0xAA40;
    src_words[1] = 0xBB20;
    cmd(vram_w(0x40) | 0x80u);
    run_to(now + 500);
    reg(1, 0x40);
    run_frames(2);
    CHECK_EQ(px(0, 0) & 511u, 0);
    CHECK_EQ(px(1, 0) & 511u, 6);
    CHECK_EQ(px(2, 1) & 511u, 6);
}

TEST(md_vdp_shadow_highlight_modes)
{
    picture_setup(true);
    reg(12, 0x89);
    map_a(0, 0, 1);
    map_a(1, 0, 0x8000 | 1);
    v.cram[0x3E] = 0x1FF;
    tile(4, 14);
    tile(5, 15);
    sprite(0, 128 + 16, 128, 0, 0x6000 | 4, 1);
    sprite(1, 128 + 24, 128, 0, 0x6000 | 5, 0);
    show();
    CHECK_EQ(px(16, 1), 1u << 11 | 1u << 9 | 0x000);
    CHECK_EQ(px(0, 0), 0u << 9 | 0x007);
    CHECK_EQ(px(8, 0), 1u << 9 | 0x007);
    CHECK_EQ(px(16, 0), 1u << 11 | 1u << 9 | 0x000);
    CHECK_EQ(px(24, 0), 1u << 11 | 0u << 9 | 0x000);
    CHECK_EQ(px(40, 0), 1u << 11 | 0u << 9 | 0x000);
    CHECK_EQ(md_vdp_rgb(px(0, 0)), 0x820000u);
    CHECK_EQ(md_vdp_rgb((uint16_t)(2u << 9 | 0x007)), 0xFF8282u);
}

TEST(md_vdp_rs_flags_select_independent_line_width_and_clock)
{
    static const uint8_t flags[] = {0, 1, 0x81, 0x80};
    static const unsigned duration[] = {3420, 3360, 3420, 2736};
    for (unsigned i = 0; i < 4; i++) {
        boot(false);
        mode5(false, true);
        reg(12, flags[i]);
        run_to(MD_VDP_LINE_MCLK);
        run_to(now + duration[i] - 1);
        CHECK_EQ(v.tick, flags[i] & 1 ? 209 : 170);
        run_to(now + 1);
        CHECK_EQ(v.tick, 0);
    }
}

TEST(md_vdp_v30_then_v28_skips_the_border_and_keeps_hirq_counting)
{
    picture_setup(true);
    map_a(0, 28, 1);
    reg(10, 5);
    show();
    while (v.st.vcounter != 220)
        run_to(now + 16);
    reg(1, 0x4C);
    while (v.st.vcounter != 226)
        run_to(now + 16);
    reg(1, 0x44);
    while (v.st.vcounter != 232)
        run_to(now + 16);
    CHECK(!v.st.vblank);
    uint8_t counter = v.irq.h_counter;
    run_to(now + MD_VDP_LINE_MCLK);
    CHECK_EQ(v.irq.h_counter, counter ? counter - 1 : 5);
    CHECK_EQ(px(0, 231), 1u << 9 | 0x007);
    run_frames(1);
    CHECK_EQ(v.height, 232);
    map_a(0, 31, 2);
    while (v.st.vcounter != 220)
        run_to(now + 16);
    reg(1, 0x4C);
    while (v.st.vcounter != 226)
        run_to(now + 16);
    reg(1, 0x44);
    run_frames(1);
    CHECK_EQ(v.last_rows_drawn, 243);
    CHECK_EQ(v.height, 243);
    CHECK_EQ(px(0, 10) & 511u, 0x038);
    CHECK_EQ(v.row_width[242], 320);
}

TEST(md_vdp_short_frame_after_a_v30_switch_is_blank)
{
    setup_pal = true;
    picture_setup(true);
    setup_pal = false;
    map_a(0, 0, 1);
    show();
    uint16_t before = px(0, 0);
    CHECK_EQ(v.last_rows_drawn, 224u);
    while (v.st.vcounter != 0x100)
        run_to(now + 16);
    reg(1, 0x4C);
    int f = frames;
    while (frames == f)
        run_to(now + 16);
    CHECK_EQ(v.last_rows_drawn, 224u);
    uint64_t start = v.clock;
    run_frames(1);
    CHECK(v.clock - start < 20u * MD_VDP_LINE_MCLK);
    CHECK_EQ(v.last_rows_drawn, 0u);
    CHECK(before != 0u);
    for (unsigned y = 0; y < 240; y++)
        for (unsigned x = 0; x < 320; x++)
            CHECK_EQ(px(x, y), 0u);
    run_frames(1);
    CHECK_EQ(v.last_rows_drawn, 240u);
}

TEST(md_vdp_interlace_double_resolution_uses_both_fields)
{
    picture_setup(true);
    reg(12, 0x87);
    for (unsigned r = 0; r < 32; r++)
        v.vram[32 * 1 + r] = r < 16 ? 0x1111 : 0x2222;
    map_a(0, 0, 1);
    show();
    run_frames(1);
    CHECK_EQ(v.height, 448u);
    CHECK_EQ(px(0, 0), 1u << 9 | 0x007);
    CHECK_EQ(px(0, 1), 1u << 9 | 0x007);
    CHECK_EQ(px(0, 8), 1u << 9 | 0x038);
    CHECK_EQ(px(0, 15), 1u << 9 | 0x038);
    CHECK_EQ(stat() & 0x10, v.st.field ? 0x10 : 0);
}

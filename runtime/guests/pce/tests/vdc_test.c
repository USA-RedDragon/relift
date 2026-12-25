/**
 * @file vdc_test.c
 * @brief HuC6270 register behavior on the PC Engine bus: VRAM access with
 * auto-increment, the status bits, the VBlank and raster interrupts at the
 * lines the timing registers give, the 16-per-line sprite limit, the
 * SATB and VRAM-VRAM transfers.
 *
 * With the power-on timing (VSW 2, VDS 15, VDW 239, 4 master clocks per
 * dot) a frame has VSW+1 sync lines and VDS+2 start lines, so the display
 * starts at line 20 and VBlank comes at the end of line 259; the raster
 * counter is 64 on the line before the first display line and compares
 * HDW*8+4 dots after HDS (here dot 276 of the line).
 */
#include "machine.h"
#include "runner.h"

static pce_machine m;

#define LINE PCE_LINE_CLOCKS
#define IO 0x1fe000u

static void reg(uint64_t now, uint8_t r, uint16_t v)
{
    pce_write(&m, now, IO + 0, r);
    pce_write(&m, now, IO + 2, (uint8_t)v);
    pce_write(&m, now, IO + 3, (uint8_t)(v >> 8));
}

static void reset(void) { pce_machine_reset(&m, NULL, 0, PCE_MAPPER_PLAIN, 48000); }

TEST(vram_write_read_auto_increment)
{
    reset();
    reg(0, 0x00, 0x1000);
    reg(0, 0x02, 0x1234);
    reg(0, 0x02, 0x5678);
    CHECK_EQ(m.vdc0.vram[0x1000], 0x1234);
    CHECK_EQ(m.vdc0.vram[0x1001], 0x5678);
    reg(0, 0x01, 0x1000);
    pce_write(&m, 0, IO, 0x02);
    CHECK_EQ(pce_read(&m, 0, IO + 2), 0x34);
    CHECK_EQ(pce_read(&m, 0, IO + 3), 0x12);
    CHECK_EQ(pce_read(&m, 0, IO + 2), 0x78);
    CHECK_EQ(pce_read(&m, 0, IO + 3), 0x56);
    reg(0, 0x05, 0x0800);
    reg(0, 0x00, 0x2000);
    reg(0, 0x02, 0xaaaa);
    reg(0, 0x02, 0xbbbb);
    CHECK_EQ(m.vdc0.vram[0x2000], 0xaaaa);
    CHECK_EQ(m.vdc0.vram[0x2020], 0xbbbb);
}

TEST(st_instructions_reach_the_vdc)
{
    reset();
    pce_store(&m, 0, 0, 0x00);
    pce_store(&m, 0, 1, 0x00);
    pce_store(&m, 0, 2, 0x30);
    pce_store(&m, 0, 0, 0x02);
    pce_store(&m, 0, 1, 0xcd);
    pce_store(&m, 0, 2, 0xab);
    CHECK_EQ(m.vdc0.vram[0x3000], 0xabcd);
}

TEST(vblank_irq_at_end_of_line_259)
{
    reset();
    reg(0, 0x05, 0x0008);
    pce_machine_run(&m, 260 * LINE - 1);
    CHECK_EQ(pce_video_irq(&m.video), 0);
    CHECK_EQ(pce_next_event(&m), 260u * LINE);
    pce_machine_run(&m, 260 * LINE);
    CHECK_EQ(pce_video_irq(&m.video), 1);
    CHECK_EQ(pce_read(&m, 260 * LINE, IO) & 0x20, 0x20);
    CHECK_EQ(pce_video_irq(&m.video), 0);
    CHECK_EQ(pce_read(&m, 260 * LINE, IO), 0);
}

TEST(vblank_flag_needs_its_enable)
{
    reset();
    pce_machine_run(&m, 262 * LINE);
    CHECK_EQ(pce_read(&m, 262 * LINE, IO), 0);
}

TEST(raster_irq_line_and_dot)
{
    reset();
    reg(0, 0x05, 0x0004);
    reg(0, 0x06, 64 + 10);
    uint64_t at = 29u * LINE + 276u * 4u;
    CHECK_EQ(pce_read(&m, 29u * LINE, IO) & 0x04, 0x04);
    CHECK_EQ(pce_next_event(&m), at);
    pce_machine_run(&m, at - 1);
    CHECK_EQ(pce_video_irq(&m.video), 0);
    pce_machine_run(&m, at);
    CHECK_EQ(pce_read(&m, at, IO), 0x04);
}

TEST(raster_64_is_the_line_before_the_display)
{
    reset();
    reg(0, 0x05, 0x0004);
    reg(0, 0x06, 64);
    CHECK_EQ(pce_read(&m, LINE, IO) & 0x04, 0x04);
    pce_machine_run(&m, 19u * LINE + 276u * 4u - 1);
    CHECK_EQ(pce_video_irq(&m.video), 0);
    pce_machine_run(&m, 19u * LINE + 276u * 4u);
    CHECK_EQ(pce_video_irq(&m.video), 1);
}

static void sprites_on_line0(unsigned n)
{
    reset();
    for (unsigned i = 0; i < 64; i++) {
        m.vdc0.satb[i * 4 + 0] = i < n ? 64 : 0;
        m.vdc0.satb[i * 4 + 1] = (uint16_t)(32 + i * 4);
        m.vdc0.satb[i * 4 + 2] = 0;
        m.vdc0.satb[i * 4 + 3] = 0;
    }
    reg(0, 0x05, 0x0042);
}

TEST(sixteen_sprites_on_a_line_do_not_overflow)
{
    sprites_on_line0(16);
    pce_machine_run(&m, 262u * LINE + 21u * LINE);
    CHECK_EQ(pce_read(&m, 262u * LINE + 21u * LINE, IO) & 0x02, 0);
}

TEST(seventeenth_sprite_sets_overflow)
{
    sprites_on_line0(17);
    pce_machine_run(&m, 262u * LINE + 21u * LINE);
    CHECK_EQ(pce_read(&m, 262u * LINE + 21u * LINE, IO) & 0x02, 0x02);
    CHECK_EQ(m.vdc0.object_count, 16);
}

TEST(wide_sprites_take_two_slots)
{
    sprites_on_line0(9);
    for (unsigned i = 0; i < 9; i++)
        m.vdc0.satb[i * 4 + 3] = 0x0100;
    pce_machine_run(&m, 262u * LINE + 21u * LINE);
    CHECK_EQ(pce_read(&m, 262u * LINE + 21u * LINE, IO) & 0x02, 0x02);
}

TEST(satb_dma_after_vblank)
{
    reset();
    for (unsigned i = 0; i < 256; i++)
        m.vdc0.vram[0x7f00 + i] = (uint16_t)(0x100 + i);
    reg(0, 0x0f, 0x0001);
    reg(0, 0x13, 0x7f00);
    uint64_t vbl = 260u * LINE;
    pce_machine_run(&m, vbl + 255);
    CHECK_EQ(m.vdc0.satb_active, 1);
    CHECK_EQ(pce_read(&m, vbl + 255, IO) & 0x08, 0);
    pce_machine_run(&m, vbl + 256);
    CHECK_EQ(m.vdc0.satb_active, 0);
    CHECK_EQ(m.vdc0.satb[0], 0x100);
    CHECK_EQ(m.vdc0.satb[255], 0x1ff);
    CHECK_EQ(pce_read(&m, vbl + 256, IO) & 0x08, 0x08);
}

TEST(satb_dma_needs_a_queue_or_repeat)
{
    reset();
    m.vdc0.vram[0] = 0x4242;
    reg(0, 0x0f, 0x0001);
    pce_machine_run(&m, 262u * LINE);
    CHECK_EQ(m.vdc0.satb[0], 0);
    reg(262u * LINE, 0x0f, 0x0011);
    pce_machine_run(&m, 2u * 262u * LINE);
    CHECK_EQ(m.vdc0.satb[0], 0x4242);
}

TEST(vram_dma_in_burst_mode)
{
    reset();
    for (unsigned i = 0; i < 4; i++)
        m.vdc0.vram[0x100 + i] = (uint16_t)(0xa0 + i);
    reg(0, 0x0f, 0x0002);
    reg(0, 0x10, 0x0100);
    reg(0, 0x11, 0x0200);
    reg(0, 0x12, 0x0003);
    CHECK_EQ(m.vdc0.vram_active, 1);
    pce_machine_run(&m, 4);
    CHECK_EQ(m.vdc0.vram_active, 0);
    CHECK_EQ(m.vdc0.vram[0x200], 0xa0);
    CHECK_EQ(m.vdc0.vram[0x203], 0xa3);
    CHECK_EQ(m.vdc0.vram[0x204], 0);
    CHECK_EQ(pce_read(&m, 4, IO) & 0x10, 0x10);
}

TEST(vram_dma_decrement_modes)
{
    reset();
    m.vdc0.vram[0x103] = 0x11;
    m.vdc0.vram[0x102] = 0x22;
    reg(0, 0x0f, 0x000c);
    reg(0, 0x10, 0x0103);
    reg(0, 0x11, 0x0303);
    reg(0, 0x12, 0x0001);
    pce_machine_run(&m, 8);
    CHECK_EQ(m.vdc0.vram[0x303], 0x11);
    CHECK_EQ(m.vdc0.vram[0x302], 0x22);
}

TEST(status_reads_clear_all_flags)
{
    reset();
    reg(0, 0x05, 0x000c);
    reg(0, 0x06, 64);
    pce_machine_run(&m, 261u * LINE);
    CHECK_EQ(pce_read(&m, 261u * LINE, IO) & 0x24, 0x24);
    CHECK_EQ(pce_read(&m, 261u * LINE, IO), 0);
}

TEST(memory_width_register_sets_the_map)
{
    reset();
    reg(0, 0x09, 0x0050);
    CHECK_EQ(m.vdc0.bg_width, 64);
    CHECK_EQ(m.vdc0.bg_height, 64);
    reg(0, 0x09, 0x0020);
    CHECK_EQ(m.vdc0.bg_width, 128);
    CHECK_EQ(m.vdc0.bg_height, 32);
}

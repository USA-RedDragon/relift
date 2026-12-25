/**
 * @file video_test.c
 * @brief The HuC6260 VCE and the frame loop: color table writes and reads
 * through the ports with the address stepping on the high byte, the GRB to
 * RGB table, the dot clock select, the frame length of 262 or 263 lines,
 * and a background pixel going from VRAM through the VCE into the frame.
 */
#include "machine.h"
#include "runner.h"

static pce_machine m;

#define LINE PCE_LINE_CLOCKS
#define VCE 0x1fe400u
#define IO 0x1fe000u

static void reset(void) { pce_machine_reset(&m, NULL, 0, PCE_MAPPER_PLAIN, 48000); }

static void reg(uint64_t now, uint8_t r, uint16_t v)
{
    pce_write(&m, now, IO + 0, r);
    pce_write(&m, now, IO + 2, (uint8_t)v);
    pce_write(&m, now, IO + 3, (uint8_t)(v >> 8));
}

TEST(color_table_ports)
{
    reset();
    pce_write(&m, 0, VCE + 2, 0x05);
    pce_write(&m, 0, VCE + 3, 0x01);
    pce_write(&m, 0, VCE + 4, 0xff);
    pce_write(&m, 0, VCE + 5, 0x01);
    pce_write(&m, 0, VCE + 4, 0x38);
    pce_write(&m, 0, VCE + 5, 0x00);
    CHECK_EQ(m.video.vce.cram[0x105], 0x1ff);
    CHECK_EQ(m.video.vce.cram[0x106], 0x038);
    CHECK_EQ(m.video.vce.address, 0x107);
    pce_write(&m, 0, VCE + 2, 0x05);
    pce_write(&m, 0, VCE + 3, 0x01);
    CHECK_EQ(pce_read(&m, 0, VCE + 4), 0xff);
    CHECK_EQ(pce_read(&m, 0, VCE + 5), 0xff);
    CHECK_EQ(pce_read(&m, 0, VCE + 4), 0x38);
    CHECK_EQ(pce_read(&m, 0, VCE + 5), 0xfe);
    CHECK_EQ(m.stall, 1);
}

TEST(grb_to_rgb)
{
    CHECK_EQ(pce_vce_rgb(0x000, 0), 0x000000u);
    CHECK_EQ(pce_vce_rgb(0x1ff, 0), 0xffffffu);
    CHECK_EQ(pce_vce_rgb(0x038, 0), 0xff0000u);
    CHECK_EQ(pce_vce_rgb(0x1c0, 0), 0x00ff00u);
    CHECK_EQ(pce_vce_rgb(0x007, 0), 0x0000ffu);
    CHECK_EQ(pce_vce_rgb(0x049, 0), 0x242424u);
    CHECK_EQ(pce_vce_rgb(0x1ff, 1), 0xffffffu);
    CHECK_EQ(pce_vce_rgb(0x038, 1), 0x363636u);
}

TEST(dot_clock_select)
{
    reset();
    CHECK_EQ(m.video.vce.clock, 4);
    pce_write(&m, 0, VCE, 0x01);
    CHECK_EQ(m.video.vce.clock, 3);
    pce_write(&m, 0, VCE, 0x02);
    CHECK_EQ(m.video.vce.clock, 2);
    pce_write(&m, 0, VCE, 0x03);
    CHECK_EQ(m.video.vce.clock, 2);
    pce_write(&m, 0, VCE, 0x80);
    CHECK_EQ(m.video.vce.grayscale, 1);
    CHECK_EQ(m.video.vce.clock, 4);
}

TEST(frame_is_262_lines_or_263)
{
    reset();
    pce_machine_run(&m, 262u * LINE - 1);
    CHECK_EQ(m.video.frames, 0);
    pce_machine_run(&m, 262u * LINE);
    CHECK_EQ(m.video.frames, 1);
    pce_write(&m, 262u * LINE, VCE, 0x04);
    pce_machine_run(&m, 2u * 262u * LINE);
    CHECK_EQ(m.video.frames, 1);
    pce_machine_run(&m, 2u * 262u * LINE + LINE);
    CHECK_EQ(m.video.frames, 2);
}

TEST(visible_size_follows_timing_registers)
{
    reset();
    reg(0, 0x05, 0x0080);
    pce_machine_run(&m, 2u * 262u * LINE);
    CHECK_EQ(m.video.width, 256);
    CHECK_EQ(m.video.height, 240);
    reg(2u * 262u * LINE, 0x0a, 0x0503);
    reg(2u * 262u * LINE, 0x0b, 0x0627);
    reg(2u * 262u * LINE, 0x0d, 0x00df);
    pce_write(&m, 2u * 262u * LINE, VCE, 0x01);
    pce_machine_run(&m, 4u * 262u * LINE);
    CHECK_EQ(m.video.width, 320);
    CHECK_EQ(m.video.height, 224);
}

TEST(background_pixel_reaches_the_frame)
{
    reset();
    m.vdc0.vram[0] = 0x2100;
    m.vdc0.vram[0x1000] = 0x00ff;
    m.video.vce.cram[0x21] = 0x038;
    m.video.vce.cram[0x00] = 0x007;
    reg(0, 0x05, 0x0080);
    pce_machine_run(&m, 262u * LINE + 21u * LINE);
    CHECK_EQ(m.video.fb[0][0], 0xff0000u);
    CHECK_EQ(m.video.fb[0][7], 0xff0000u);
    CHECK_EQ(m.video.fb[0][8], 0x0000ffu);
    CHECK_EQ(m.video.fb[1][0], 0x0000ffu);
}

TEST(line_buffer_holds_index_and_flags)
{
    reset();
    m.vdc0.vram[0] = 0x2100;
    m.vdc0.vram[0x1000] = 0x00ff;
    reg(0, 0x05, 0x0080);
    pce_machine_run(&m, 262u * LINE + 20u * LINE + LINE / 2);
    CHECK_EQ(m.video.line[0], 0x221);
    CHECK_EQ(m.video.line[8], 0x000);
}

TEST(sprite_pixel_with_priority_over_background)
{
    reset();
    m.vdc0.vram[0] = 0x2100;
    m.vdc0.vram[0x1000] = 0x00ff;
    m.vdc0.vram[0x0800] = 0x8000;
    m.vdc0.satb[0] = 64;
    m.vdc0.satb[1] = 32;
    m.vdc0.satb[2] = 0x0800 >> 5;
    m.vdc0.satb[3] = 0x0083;
    reg(0, 0x05, 0x00c0);
    pce_machine_run(&m, 262u * LINE + 20u * LINE + LINE / 2);
    CHECK_EQ(m.video.line[0], 0x331);
    CHECK_EQ(m.video.line[1], 0x221);
}

static uint16_t take_second(void *opaque, uint32_t dot, uint16_t out0, uint16_t out1)
{
    (void)opaque;
    (void)dot;
    return (out1 & PCE_VDC_OUT_OPAQUE) ? out1 : out0;
}

static pce_vdc second;

TEST(second_vdc_goes_through_the_mixer)
{
    reset();
    pce_video_attach_second(&m.video, &second, take_second, NULL);
    CHECK_EQ(m.video.vdc_count, 2);
    second.vram[0] = 0x3100;
    second.vram[0x1000] = 0x00ff;
    m.vdc0.vram[0] = 0x2100;
    m.vdc0.vram[0x1000] = 0x00ff;
    second.bg_enable = 1;
    reg(0, 0x05, 0x0080);
    pce_machine_run(&m, 262u * LINE + 20u * LINE + LINE / 2);
    CHECK_EQ(m.video.line[0], 0x231);
    CHECK_EQ(second.vstate, PCE_VDC_VDW);
}

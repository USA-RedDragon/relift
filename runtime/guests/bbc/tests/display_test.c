/**
 * @file display_test.c
 * @brief The 6845 to video ULA to frame path through the machine's SHEILA
 * registers: synthetic screens in modes 0, 1, 2 and 7 whose expected pixels
 * are built here from the screen bytes and the shift register rule, compared
 * by frame checksum and by pixel, one frame per VSYNC, interlace weaving and
 * the shadow screen of the B+ and the Master.
 */
#include "machine.h"
#include "runner.h"

#include <stdlib.h>
#include <string.h>

static rl_bbc_machine m;
static uint8_t os[RL_BBC_OS_SIZE];
static uint32_t frame[BBC_DISPLAY_WIDTH * BBC_DISPLAY_HEIGHT];
static unsigned fw, fh, frames;

static void on_frame(void *ctx, const uint32_t *px, unsigned w, unsigned h, unsigned stride)
{
    (void)ctx;
    fw = w;
    fh = h;
    frames++;
    for (unsigned y = 0; y < h; y++)
        memcpy(frame + (size_t)y * w, px + (size_t)y * stride, w * sizeof(uint32_t));
}

static uint64_t fnv(const uint32_t *p, size_t n)
{
    uint64_t h = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < n; i++)
        for (unsigned b = 0; b < 4; b++) {
            h ^= (p[i] >> (8 * b)) & 0xFFu;
            h *= 0x100000001b3ull;
        }
    return h;
}

static void wr(uint16_t a, uint8_t v) { rl_bbc_write(&m, a, v, 0); }

static void boot(rl_bbc_model model)
{
    memset(os, 0xEA, sizeof os);
    rl_bbc_config cfg = {model, os, sizeof os, NULL};
    CHECK(rl_bbc_power_on(&m, &cfg));
    rl_bbc_set_frame_hook(&m, on_frame, NULL);
    fw = fh = frames = 0;
}

static void crtc(const uint8_t *regs, unsigned n)
{
    for (unsigned r = 0; r < n; r++) {
        wr(0xFE00, (uint8_t)r);
        wr(0xFE01, regs[r]);
    }
}

static void run_frames(unsigned want, uint64_t limit)
{
    uint64_t t = 0;
    while (frames < want && t < limit) {
        t += 1000;
        rl_bbc_run_to(&m, t);
    }
    CHECK(frames >= want);
}

static uint32_t rgb(unsigned c)
{
    return 0xFF000000u | ((c & 1u) ? 0xFF0000u : 0) | ((c & 2u) ? 0xFF00u : 0) | ((c & 4u) ? 0xFFu : 0);
}

static unsigned bit(uint8_t d, int n) { return n < 0 ? 1u : (d >> n) & 1u; }

static unsigned logical(uint8_t d, unsigned p)
{
    int s = (int)p;
    return (bit(d, 7 - s) << 3) | (bit(d, 5 - s) << 2) | (bit(d, 3 - s) << 1) | bit(d, 1 - s);
}

static void palette(unsigned mode)
{
    static const uint8_t two[4] = {0, 1, 3, 7};
    for (unsigned n = 0; n < 16; n++) {
        unsigned phys;
        if (mode == 0)
            phys = (n & 8) ? 7 : 0;
        else if (mode == 1)
            phys = two[(((n >> 3) & 1u) << 1) | ((n >> 1) & 1u)];
        else
            phys = n & 7;
        wr(0xFE21, (uint8_t)((n << 4) | (phys ^ 7u)));
    }
}

static uint8_t screen_byte(unsigned x, unsigned ra) { return (uint8_t)(x * 37u + ra * 11u + 5u); }

static void bitmap(unsigned mode, uint8_t control, unsigned ppb, unsigned width)
{
    static const uint8_t regs[14] = {127, 80, 98, 0x28, 38, 0, 32, 34, 1, 7, 0x67, 8, 6, 0};
    boot(RL_BBC_B);
    crtc(regs, 14);
    wr(0xFE20, control);
    palette(mode);
    for (unsigned ra = 0; ra < 8; ra++)
        for (unsigned x = 0; x < 80; x++)
            m.ram[0x3000 + x * 8 + ra] = screen_byte(x, ra);
    run_frames(4, 600000);
    CHECK_EQ(fw, 640u);
    CHECK_EQ(fh, 256u);
    static uint32_t want[640 * 256];
    for (size_t i = 0; i < 640 * 256; i++)
        want[i] = 0xFF000000u;
    for (unsigned ra = 0; ra < 8; ra++)
        for (unsigned x = 0; x < 80; x++) {
            uint8_t d = screen_byte(x, ra);
            for (unsigned p = 0; p < ppb; p++) {
                unsigned idx = logical(d, p);
                unsigned c;
                if (mode == 0)
                    c = (idx & 8) ? 7 : 0;
                else if (mode == 1) {
                    static const uint8_t two[4] = {0, 1, 3, 7};
                    c = two[(((idx >> 3) & 1u) << 1) | ((idx >> 1) & 1u)];
                } else
                    c = idx & 7;
                for (unsigned k = 0; k < width; k++)
                    want[ra * 640 + x * ppb * width + p * width + k] = rgb(c);
            }
        }
    CHECK_EQ(fnv(frame, 640 * 256), fnv(want, 640 * 256));
    CHECK(memcmp(frame, want, sizeof want) == 0);
    CHECK(frames >= 4);
    rl_bbc_power_off(&m);
}

TEST(mode_0_draws_one_bit_pixels_640_wide)
{
    bitmap(0, 0x9C, 8, 1);
}

TEST(mode_1_draws_two_bit_pixels_doubled)
{
    bitmap(1, 0xD8, 4, 2);
}

TEST(mode_2_draws_four_bit_pixels_quadrupled)
{
    bitmap(2, 0xF4, 2, 4);
}

TEST(mode_7_draws_teletext_graphics_with_the_interlaced_fields_woven)
{
    static const uint8_t regs[14] = {63, 40, 51, 0x24, 30, 2, 25, 28, 0x93, 18, 0x67, 8, 0x28, 0};
    boot(RL_BBC_B);
    crtc(regs, 14);
    wr(0xFE20, 0x4B);
    m.ram[0x7C00] = 0x12;
    for (unsigned x = 1; x < 40; x++)
        m.ram[0x7C00 + x] = 0x7F;
    run_frames(6, 1200000);
    CHECK_EQ(fw, 480u);
    CHECK_EQ(fh, 500u);
    static uint32_t want[480 * 500];
    for (size_t i = 0; i < 480 * 500; i++)
        want[i] = 0xFF000000u;
    for (unsigned y = 0; y < 20; y++)
        for (unsigned x = 12; x < 480; x++)
            want[y * 480 + x] = rgb(2);
    CHECK_EQ(fnv(frame, 480 * 500), fnv(want, 480 * 500));
    CHECK(memcmp(frame, want, sizeof want) == 0);
    rl_bbc_power_off(&m);
}

TEST(a_noninterlaced_frame_is_not_woven_and_each_vsync_delivers_one_frame)
{
    static const uint8_t regs[14] = {127, 80, 98, 0x28, 38, 0, 32, 34, 0, 7, 0x67, 8, 6, 0};
    boot(RL_BBC_B);
    crtc(regs, 14);
    wr(0xFE20, 0x9C);
    palette(0);
    run_frames(2, 300000);
    unsigned before = frames;
    rl_bbc_run_to(&m, 1000000);
    CHECK(frames > before);
    CHECK_EQ(fh, 256u);
    rl_bbc_power_off(&m);
}

TEST(bplus_vdusel_and_master_acccon_d_show_the_shadow_screen)
{
    static const uint8_t regs[14] = {127, 80, 98, 0x28, 38, 0, 32, 34, 1, 7, 0x67, 8, 6, 0};
    for (unsigned model = RL_BBC_BPLUS; model <= RL_BBC_MASTER; model++) {
        boot((rl_bbc_model)model);
        crtc(regs, 14);
        wr(0xFE20, 0x9C);
        palette(0);
        m.ram[0x3000] = 0x00;
        m.ram[0xB000] = 0x80;
        run_frames(3, 400000);
        CHECK_EQ(frame[0], 0xFF000000u);
        frames = 0;
        if (model == RL_BBC_BPLUS)
            wr(0xFE34, 0x80);
        else
            wr(0xFE34, RL_BBC_ACC_D);
        run_frames(3, 800000);
        CHECK_EQ(frame[0], rgb(7));
        rl_bbc_power_off(&m);
    }
}

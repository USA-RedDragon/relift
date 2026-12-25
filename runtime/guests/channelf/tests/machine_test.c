/**
 * @file machine_test.c
 * @brief The Channel F machine on synthetic data: VRAM writes through the
 * port sequence, palette rows, the tone generator at the sample level, the
 * controller and button bits, the 3853 timer interrupt into the F8 hook,
 * board banking, the 2102 bit RAM and the frame clock.
 */
#include "channelf.h"
#include "runner.h"

static channelf m;
static uint8_t mem[RL_F8_WINDOW];
static uint8_t bios[CHANNELF_BIOS_SIZE];
static uint8_t rom[CHANNELF_MULTI_SIZE];

static void boot(channelf_board board, size_t rom_len, channelf_region region)
{
    for (size_t i = 0; i < sizeof bios; i++)
        bios[i] = (uint8_t)(i ^ 0x5A);
    for (size_t i = 0; i < sizeof rom; i++)
        rom[i] = (uint8_t)(i >> 12);
    CHECK_EQ(channelf_init(&m, mem, bios, sizeof bios, rom, rom_len, board, region, 44100), 0);
}

static void plot(uint8_t x, uint8_t y, uint8_t colour_byte, uint64_t now)
{
    channelf_port_out(&m, 1, colour_byte, now);
    channelf_port_out(&m, 4, (uint8_t)~x, now);
    channelf_port_out(&m, 5, (uint8_t)~y, now);
    channelf_port_out(&m, 0, 0x60, now);
    channelf_port_out(&m, 0, 0x00, now);
}

TEST(memory_map_bios_cart_open_bus)
{
    boot(CHANNELF_BOARD_ROM, 0x800, CHANNELF_NTSC);
    CHECK_EQ(channelf_mem_read(&m, 0x0000), 0x5A);
    CHECK_EQ(channelf_mem_read(&m, 0x07FF), (uint8_t)(0x7FF ^ 0x5A));
    CHECK_EQ(channelf_mem_read(&m, 0x0800), 0);
    CHECK_EQ(channelf_mem_read(&m, 0x1000), 0xFF);
    CHECK_EQ(channelf_mem_read(&m, 0x2800), 0xFF);
    channelf_mem_write(&m, 0x0800, 0x77, 10);
    CHECK_EQ(channelf_mem_read(&m, 0x0800), 0);
    CHECK(channelf_is_device(&m, 0x2800));
}

TEST(bad_bios_or_image_size_is_refused)
{
    CHECK_EQ(channelf_init(&m, mem, bios, 0x400, rom, 0x800, CHANNELF_BOARD_ROM, CHANNELF_NTSC, 44100), -1);
    CHECK_EQ(channelf_init(&m, mem, bios, sizeof bios, rom, 0x800, CHANNELF_BOARD_MULTI, CHANNELF_NTSC, 44100), -1);
    CHECK_EQ(channelf_init(&m, mem, bios, sizeof bios, rom, 0x3000, CHANNELF_BOARD_RAM3853, CHANNELF_NTSC, 44100), -1);
}

TEST(ram3853_board_reads_and_writes_its_ram)
{
    boot(CHANNELF_BOARD_RAM3853, 0x1000, CHANNELF_NTSC);
    CHECK(!channelf_is_device(&m, 0x2800));
    CHECK(!channelf_is_device(&m, 0x2FFF));
    CHECK(channelf_is_device(&m, 0x3000));
    channelf_mem_write(&m, 0x2800, 0xA5, 1);
    channelf_mem_write(&m, 0x2FFF, 0x5A, 2);
    CHECK_EQ(channelf_mem_read(&m, 0x2800), 0xA5);
    CHECK_EQ(channelf_mem_read(&m, 0x2FFF), 0x5A);
    CHECK_EQ(channelf_mem_read(&m, 0x3000), 0xFF);
}

TEST(multicart_bank_register_maps_8k_and_the_half_bank)
{
    boot(CHANNELF_BOARD_MULTI, CHANNELF_MULTI_SIZE, CHANNELF_NTSC);
    CHECK_EQ(channelf_mem_read(&m, 0x0800), 0x00);
    CHECK_EQ(channelf_mem_read(&m, 0x1800), 0x01);
    channelf_mem_write(&m, CHANNELF_BANK_ADDR, 3, 5);
    CHECK_EQ(channelf_mem_read(&m, 0x0800), 0x06);
    CHECK_EQ(channelf_mem_read(&m, 0x1800), 0x07);
    channelf_mem_write(&m, CHANNELF_BANK_ADDR, 0x20 | 3, 6);
    CHECK_EQ(channelf_mem_read(&m, 0x0800), 0x07);
    channelf_mem_write(&m, CHANNELF_BANK_ADDR, 0x1F, 7);
    CHECK_EQ(channelf_mem_read(&m, 0x27FF), 0x3F);
    CHECK_EQ(channelf_mem_read(&m, 0x2800), 0x00);
    CHECK_EQ(channelf_multi_offset(0x21, 0x10), 0x3010u);
}

TEST(bit_ram_2102_on_ports_24_25_stores_and_returns_bits)
{
    boot(CHANNELF_BOARD_RAM2102_24, 0x800, CHANNELF_NTSC);
    channelf_port_out(&m, 0x25, 0x81, 1);
    channelf_port_out(&m, 0x24, 0x08 | 0x04 | 0x01, 2);
    uint16_t addr = m.bitram.addr;
    CHECK_EQ(m.bitram.bits[addr], 1);
    channelf_port_out(&m, 0x24, 0x04, 3);
    CHECK_EQ(channelf_port_in(&m, 0x24, 4) & 0x80, 0x80);
    channelf_port_out(&m, 0x25, 0x00, 5);
    channelf_port_out(&m, 0x24, 0x00, 6);
    CHECK_EQ(channelf_port_in(&m, 0x24, 7) & 0x80, 0);
    CHECK_EQ(channelf_port_in(&m, 0x25, 8), 0x00);
    CHECK_EQ(channelf_port_in(&m, 0x20, 9), 0);
}

TEST(bit_ram_2102_address_shuffle_matches_the_latch_wiring)
{
    channelf_2102 r = {0};
    channelf_2102_reset(&r);
    channelf_2102_write(&r, 1, 0x01);
    CHECK_EQ(r.addr_latch, 0x001);
    channelf_2102_write(&r, 1, 0x10);
    CHECK_EQ(r.addr_latch, 0x002);
    channelf_2102_write(&r, 1, 0x02);
    CHECK_EQ(r.addr_latch, 0x010);
    channelf_2102_write(&r, 1, 0x80);
    CHECK_EQ(r.addr_latch, 0x200);
    channelf_2102_write(&r, 0, 0x02);
    CHECK_EQ(r.addr_latch, 0x208);
    channelf_2102_write(&r, 0, 0x04);
    CHECK_EQ(r.addr_latch, 0x204);
}

TEST(bit_ram_2102_on_ports_20_21)
{
    boot(CHANNELF_BOARD_RAM2102_20, 0x800, CHANNELF_NTSC);
    channelf_port_out(&m, 0x21, 0x42, 1);
    channelf_port_out(&m, 0x20, 0x09, 2);
    channelf_port_out(&m, 0x20, 0x00, 3);
    CHECK_EQ(channelf_port_in(&m, 0x20, 4) & 0x80, 0x80);
    CHECK_EQ(channelf_port_in(&m, 0x21, 5), 0x42);
    CHECK_EQ(channelf_port_in(&m, 0x24, 6), 0);
}

TEST(vram_write_strobe_lands_at_the_pixel)
{
    boot(CHANNELF_BOARD_ROM, 0x800, CHANNELF_NTSC);
    plot(10, 20, 0x40, 100);
    CHECK_EQ(m.video.vram[20][10], 2);
    plot(127, 63, 0x80, 200);
    CHECK_EQ(m.video.vram[63][127], 1);
    plot(0, 0, 0x00, 300);
    CHECK_EQ(m.video.vram[0][0], 3);
    plot(0, 0, 0xC0, 400);
    CHECK_EQ(m.video.vram[0][0], 0);
    channelf_port_out(&m, 4, (uint8_t)~5, 500);
    channelf_port_out(&m, 0, 0x40, 500);
    CHECK_EQ(m.video.vram[20][5], 0);
    channelf_port_out(&m, 0, 0x60, 501);
    channelf_port_out(&m, 4, (uint8_t)~6, 502);
    channelf_port_out(&m, 0, 0x60, 503);
    CHECK_EQ(m.video.vram[20][6], 0);
}

TEST(palette_rows_follow_columns_125_and_126)
{
    boot(CHANNELF_BOARD_ROM, 0x800, CHANNELF_NTSC);
    CHECK_EQ(channelf_video_palette(&m.video, 10), 0);
    CHECK_EQ(channelf_video_rgb(&m.video, 20, 10), CHANNELF_BLACK);
    plot(20, 10, 0x40, 1);
    CHECK_EQ(channelf_video_rgb(&m.video, 20, 10), CHANNELF_WHITE);
    plot(125, 10, 0xFF, 2);
    plot(126, 10, 0x00, 3);
    CHECK_EQ(channelf_video_palette(&m.video, 10), 1);
    CHECK_EQ(channelf_video_rgb(&m.video, 21, 10), CHANNELF_GREY);
    CHECK_EQ(channelf_video_rgb(&m.video, 20, 10), CHANNELF_RED);
    plot(125, 10, 0x00, 4);
    plot(126, 10, 0xFF, 5);
    CHECK_EQ(channelf_video_rgb(&m.video, 21, 10), CHANNELF_LIGHT_BLUE);
    plot(126, 10, 0x00, 6);
    CHECK_EQ(channelf_video_rgb(&m.video, 21, 10), CHANNELF_LIGHT_GREEN);
    plot(22, 10, 0x80, 7);
    plot(23, 10, 0x00, 8);
    CHECK_EQ(channelf_video_rgb(&m.video, 22, 10), CHANNELF_BLUE);
    CHECK_EQ(channelf_video_rgb(&m.video, 23, 10), CHANNELF_GREEN);
    CHECK_EQ(channelf_video_palette(&m.video, 11), 0);
}

TEST(render_crops_the_visible_window)
{
    static uint32_t out[CHANNELF_SCREEN_W * CHANNELF_SCREEN_H];
    boot(CHANNELF_BOARD_ROM, 0x800, CHANNELF_NTSC);
    plot(CHANNELF_SCREEN_X, CHANNELF_SCREEN_Y, 0x40, 1);
    plot(CHANNELF_SCREEN_X + CHANNELF_SCREEN_W - 1, CHANNELF_SCREEN_Y + CHANNELF_SCREEN_H - 1, 0x40, 2);
    plot(CHANNELF_SCREEN_X - 1, CHANNELF_SCREEN_Y, 0x40, 3);
    channelf_render(&m, out, CHANNELF_SCREEN_W);
    CHECK_EQ(out[0], CHANNELF_WHITE);
    CHECK_EQ(out[1], CHANNELF_BLACK);
    CHECK_EQ(out[CHANNELF_SCREEN_W * CHANNELF_SCREEN_H - 1], CHANNELF_WHITE);
}

static int count_rising(const int16_t *pcm, size_t frames)
{
    int edges = 0;
    for (size_t i = 1; i < frames; i++)
        if (pcm[2 * (i - 1)] < 0 && pcm[2 * i] > 0)
            edges++;
    return edges;
}

static size_t take_second(int16_t *pcm, size_t max)
{
    size_t n = 0;
    for (uint64_t f = 1; f <= 60; f++)
        n += channelf_audio_take(&m, channelf_frame_start(&m, f), pcm + 2 * n, max - n);
    return n;
}

TEST(tone_frequencies_at_the_sample_level)
{
    static int16_t pcm[2 * 44200];
    static const uint8_t bytes[3] = {0x40, 0x80, 0xC0};
    static const int hz[3] = {1000, 500, 120};
    for (int t = 0; t < 3; t++) {
        boot(CHANNELF_BOARD_ROM, 0x800, CHANNELF_NTSC);
        channelf_port_out(&m, 5, bytes[t], 0);
        size_t n = take_second(pcm, 44200);
        CHECK(n >= 44100 && n <= 44101);
        CHECK_EQ(m.tone.dropped, 0u);
        int edges = count_rising(pcm, n);
        CHECK(edges >= hz[t] - 1 && edges <= hz[t]);
        CHECK_EQ(pcm[0], pcm[1]);
    }
    CHECK_EQ(channelf_tone_hz(0), 0u);
}

TEST(tone_decays_and_silence_is_zero)
{
    static int16_t pcm[2 * 4096];
    boot(CHANNELF_BOARD_ROM, 0x800, CHANNELF_NTSC);
    channelf_port_out(&m, 5, 0x40, 0);
    size_t n = channelf_audio_take(&m, 89488, pcm, 4096);
    CHECK(n > 2000);
    int first = pcm[0] < 0 ? -pcm[0] : pcm[0];
    int last = pcm[2 * (n - 1)] < 0 ? -pcm[2 * (n - 1)] : pcm[2 * (n - 1)];
    CHECK_EQ(first, CHANNELF_TONE_LEVEL);
    CHECK(last < first);
    CHECK(last > 0);
    channelf_port_out(&m, 5, 0x00, 89488);
    n = channelf_audio_take(&m, 2 * 89488, pcm, 4096);
    CHECK(n > 2000);
    for (size_t i = 0; i < n; i++)
        CHECK_EQ(pcm[2 * i], 0);
}

TEST(console_buttons_and_controllers_read_active_low)
{
    boot(CHANNELF_BOARD_ROM, 0x800, CHANNELF_NTSC);
    channelf_port_out(&m, 0, 0, 1);
    channelf_port_out(&m, 1, 0, 1);
    channelf_port_out(&m, 4, 0, 1);
    CHECK_EQ(channelf_port_in(&m, 0, 2), 0xFF);
    CHECK_EQ(channelf_port_in(&m, 1, 2), 0xFF);
    channelf_set_input(&m, 3, CHANNELF_START | CHANNELF_TIME, CHANNELF_PUSH | CHANNELF_RIGHT,
                       CHANNELF_TWIST_CW | CHANNELF_BACK);
    CHECK_EQ(channelf_port_in(&m, 0, 4), (uint8_t)~(CHANNELF_START | CHANNELF_TIME));
    CHECK_EQ(channelf_port_in(&m, 1, 4), (uint8_t)~(CHANNELF_PUSH | CHANNELF_RIGHT));
    CHECK_EQ(channelf_port_in(&m, 4, 4), (uint8_t)~(CHANNELF_TWIST_CW | CHANNELF_BACK));
    channelf_port_out(&m, 0, 0x40, 5);
    CHECK_EQ(channelf_port_in(&m, 1, 6), 0xFF);
    CHECK_EQ(channelf_port_in(&m, 0, 6), (uint8_t)~(0x40 | CHANNELF_START | CHANNELF_TIME));
    channelf_port_out(&m, 0, 0, 7);
    channelf_set_input(&m, 8, 0, CHANNELF_PULL | CHANNELF_FORWARD | CHANNELF_LEFT | CHANNELF_TWIST_CCW, 0);
    CHECK_EQ(channelf_port_in(&m, 1, 9), (uint8_t)~0x5A);
    CHECK_EQ(channelf_port_in(&m, 4, 9), 0xFF);
}

TEST(native_ports_declare_console_and_two_controllers)
{
    CHECK_EQ(channelf_ports_count, 3u);
    CHECK_EQ(channelf_ports[0].count, 4u);
    CHECK_EQ(channelf_ports[1].count, 8u);
    CHECK_EQ(channelf_ports[2].count, 8u);
}

TEST(f3853_shift_register_counts)
{
    CHECK_EQ(f3853_counts(0xFE), 0xFE);
    CHECK_EQ(f3853_counts(0xFF), 0xFF);
    uint8_t reg = 0xFE;
    uint8_t in = (uint8_t)(((reg >> 7) ^ (reg >> 5) ^ (reg >> 4) ^ (reg >> 3) ^ 1u) & 1u);
    uint8_t next = (uint8_t)(reg << 1 | in);
    CHECK_EQ(f3853_counts(next), 0xFD);
}

TEST(f3853_timer_interrupt_reaches_the_f8_hook_with_its_vector)
{
    static const rl_guest_desc guest = {.name = "channelf-test", .page_size = 0x1000, .address_bits = 17,
                                        .tick_hz = 1789772};
    CHECK(rl_core_init(&guest, rl_f8_cpu()) == 0);
    struct rl_thread *th = rl_thread_alloc();
    CHECK(th != NULL);
    rl_ctx *c = th->ctx;
    boot(CHANNELF_BOARD_RAM3853, 0x800, CHANNELF_NTSC);
    channelf_port_out(&m, 0x0C, 0x12, 0);
    channelf_port_out(&m, 0x0D, 0xB4, 0);
    CHECK_EQ(channelf_port_in(&m, 0x0C, 0), 0x12);
    CHECK_EQ(channelf_port_in(&m, 0x0D, 0), 0xB4);
    channelf_port_out(&m, 0x0E, 0x03, 0);
    channelf_port_out(&m, 0x0F, 0xFE, 100);
    uint64_t due = 100 + (uint64_t)F3853_PRESCALER * 0xFE;
    CHECK_EQ(channelf_next_event(&m) <= due, 1);
    CHECK_EQ(f3853_next_event(&m.smi), due);
    channelf_catch_up(&m, due - 1);
    CHECK(!channelf_int_req(&m));
    channelf_catch_up(&m, due);
    CHECK(channelf_int_req(&m));

    c->ints = channelf_ints(&m);
    rl_irq_hook *hook = rl_f8_irq_hook();
    CHECK_EQ(hook(c, mem, 0x0900), RL_NO_IRQ);
    c->icb = 1;
    c->hold = 1;
    CHECK_EQ(hook(c, mem, 0x0900), RL_NO_IRQ);
    c->hold = 0;
    CHECK_EQ(hook(c, mem, 0x0900), RL_F8_ENTRY + RL_F8_ENTRY_VECTORED);
    CHECK_EQ(c->pc, 0x0900);
    CHECK(!channelf_int_req(&m));
    const rl_f8_bus *bus = channelf_bus(&m);
    CHECK_EQ(rl_f8_bus_read(bus, RL_F8_VECTOR, due), 0x34);
    CHECK_EQ(rl_f8_bus_read(bus, RL_F8_VECTOR + 1u, due), 0x12);
    CHECK_EQ(f3853_next_event(&m.smi), due + (uint64_t)F3853_PRESCALER * 0xFF);
    rl_thread_free(th);
}

TEST(f3853_external_interrupt_sets_vector_bit_7)
{
    f3853 d;
    f3853_reset(&d);
    f3853_write(&d, 0, 0, 0x08);
    f3853_write(&d, 0, 1, 0x00);
    f3853_write(&d, 0, 2, 0x01);
    f3853_ext_int(&d, 1, true);
    CHECK(f3853_int_req(&d));
    CHECK_EQ(f3853_acknowledge(&d), 0x0880);
    CHECK(!f3853_int_req(&d));
    f3853_ext_int(&d, 2, true);
    CHECK(!f3853_int_req(&d));
    f3853_write(&d, 3, 3, 0xFF);
    CHECK_EQ(f3853_next_event(&d), F3853_NEVER);
}

TEST(rom_board_has_no_3853)
{
    boot(CHANNELF_BOARD_ROM, 0x800, CHANNELF_NTSC);
    channelf_port_out(&m, 0x0C, 0x12, 0);
    CHECK_EQ(channelf_port_in(&m, 0x0C, 0), 0);
    CHECK(!channelf_int_req(&m));
}

TEST(frame_clock_counts_60_ntsc_and_50_pal_frames_per_second)
{
    boot(CHANNELF_BOARD_ROM, 0x800, CHANNELF_NTSC);
    channelf_catch_up(&m, 1789772);
    CHECK_EQ(m.frames, 59u);
    channelf_catch_up(&m, 1789773);
    CHECK_EQ(m.frames, 60u);
    CHECK_EQ(channelf_frame_start(&m, 1), 29830u);
    CHECK_EQ(channelf_next_event(&m), channelf_frame_start(&m, 61));
    boot(CHANNELF_BOARD_ROM, 0x800, CHANNELF_PAL);
    channelf_catch_up(&m, 2000000);
    CHECK_EQ(m.frames, 50u);
    CHECK_EQ(channelf_frame_start(&m, 1), 40000u);
}

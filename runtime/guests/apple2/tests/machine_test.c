/**
 * @file machine_test.c
 * @brief The Apple II machine on synthetic ROM images: the language card's
 * double-read rule and banks, every IIe MMU switch with its status read, the
 * 80STORE and PAGE2 text page, ALTZP, INTCXROM, SLOTC3ROM and $CFFF, the
 * keyboard strobe, paddle and vertical blank timing, the speaker to PCM,
 * the cassette toggles, slot cards and the save state round trip.
 */
#include "machine.h"
#include "runner.h"

#include <string.h>

static a2_machine m;
static uint8_t win[0x10000];
static uint8_t rom[0x4000];
static uint8_t slot_rom[256];
static uint8_t slot_xrom[0x800];
static uint32_t card_regs[16];
static unsigned card_last;

static void boot(a2_model model, bool lc)
{
    for (size_t i = 0; i < sizeof rom; i++)
        rom[i] = (uint8_t)(0x40u + (i >> 8));
    memset(win, 0xEE, sizeof win);
    a2_config cfg = {.model = model, .aux = model >= A2_IIE, .lang_card = lc, .rom = rom, .rom_len = sizeof rom,
                     .audio_rate = 44100};
    memset(&m, 0, sizeof m);
    CHECK_EQ(a2_init(&m, &cfg, win), 0);
}

static uint8_t rd(uint16_t a) { return a2_read(&m, a, m.s.now + 1); }
static void wr(uint16_t a, uint8_t v) { a2_write(&m, a, v, m.s.now + 1); }

TEST(a2_rom_sizes_and_window)
{
    boot(A2_IIPLUS, false);
    CHECK_EQ(rd(0xD000), 0x50);
    CHECK_EQ(rd(0xFFFF), 0x7F);
    CHECK_EQ(win[0xF800], 0x78);
    a2_config bad = {.model = A2_II, .rom = rom, .rom_len = 0x1234};
    CHECK_EQ(a2_init(&m, &bad, win), -1);
    wr(0xD000, 0x99);
    CHECK_EQ(rd(0xD000), 0x50);
    wr(0x1000, 0x12);
    CHECK_EQ(win[0x1000], 0x12);
    CHECK_EQ(m.s.ram[0x1000], 0);
    a2_flush(&m);
    CHECK_EQ(m.s.ram[0x1000], 0x12);
}

TEST(a2_language_card_double_read_rule)
{
    boot(A2_IIPLUS, true);
    CHECK_EQ(rd(0xD000), 0x50);
    rd(0xC083);
    wr(0xD000, 0x11);
    CHECK_EQ(rd(0xD000), 0);
    rd(0xC083);
    wr(0xD000, 0x22);
    CHECK_EQ(rd(0xD000), 0x22);
    rd(0xC080);
    CHECK_EQ(rd(0xD000), 0x22);
    wr(0xD000, 0x33);
    CHECK_EQ(rd(0xD000), 0x22);
    rd(0xC082);
    CHECK_EQ(rd(0xD000), 0x50);
}

TEST(a2_language_card_write_resets_prewrite)
{
    boot(A2_IIPLUS, true);
    rd(0xC081);
    wr(0xC081, 0);
    rd(0xC081);
    wr(0xD100, 0x44);
    rd(0xC080);
    CHECK_EQ(rd(0xD100), 0);
    rd(0xC081);
    rd(0xC081);
    wr(0xD100, 0x44);
    rd(0xC080);
    CHECK_EQ(rd(0xD100), 0x44);
}

TEST(a2_language_card_banks)
{
    boot(A2_IIPLUS, true);
    rd(0xC083);
    rd(0xC083);
    wr(0xD000, 0xB2);
    wr(0xE000, 0xEE);
    rd(0xC08B);
    rd(0xC08B);
    CHECK_EQ(rd(0xD000), 0);
    wr(0xD000, 0xB1);
    rd(0xC083);
    CHECK_EQ(rd(0xD000), 0xB2);
    CHECK_EQ(rd(0xE000), 0xEE);
    rd(0xC08B);
    CHECK_EQ(rd(0xD000), 0xB1);
    rd(0xC082);
    CHECK_EQ(rd(0xD000), 0x50);
    CHECK_EQ(rd(0xE000), 0x60);
}

TEST(a2_language_card_status_on_iie)
{
    boot(A2_IIE_ENH, true);
    CHECK(rd(0xC011) & 0x80);
    CHECK(!(rd(0xC012) & 0x80));
    rd(0xC080);
    CHECK(rd(0xC011) & 0x80);
    CHECK(rd(0xC012) & 0x80);
    rd(0xC088);
    CHECK(!(rd(0xC011) & 0x80));
}

TEST(a2_iie_mmu_switches_and_status)
{
    boot(A2_IIE_ENH, true);
    static const struct {
        uint16_t on, off, status;
    } sw[] = {{0xC001, 0xC000, 0xC018}, {0xC003, 0xC002, 0xC013}, {0xC005, 0xC004, 0xC014},
              {0xC007, 0xC006, 0xC015}, {0xC009, 0xC008, 0xC016}, {0xC00B, 0xC00A, 0xC017},
              {0xC00D, 0xC00C, 0xC01F}, {0xC00F, 0xC00E, 0xC01E}};
    for (size_t i = 0; i < sizeof sw / sizeof *sw; i++) {
        CHECK(!(rd(sw[i].status) & 0x80));
        wr(sw[i].on, 0);
        CHECK(rd(sw[i].status) & 0x80);
        wr(sw[i].off, 0);
        CHECK(!(rd(sw[i].status) & 0x80));
    }
    rd(0xC050);
    rd(0xC054);
    CHECK(!(rd(0xC01A) & 0x80));
    rd(0xC051);
    CHECK(rd(0xC01A) & 0x80);
    rd(0xC053);
    CHECK(rd(0xC01B) & 0x80);
    rd(0xC055);
    CHECK(rd(0xC01C) & 0x80);
    rd(0xC057);
    CHECK(rd(0xC01D) & 0x80);
}

TEST(a2_status_low_bits_are_the_floating_bus)
{
    boot(A2_IIE_ENH, true);
    CHECK_EQ(rd(0xC013), 0x00);
    a2_set_float_bus(&m, NULL, NULL);
    CHECK_EQ(rd(0xC01A) & 0x7F, 0);
}

static uint8_t fb_value(void *user, uint64_t now)
{
    (void)user;
    (void)now;
    return 0x2A;
}

TEST(a2_floating_bus_callback)
{
    boot(A2_IIE_ENH, true);
    a2_set_float_bus(&m, fb_value, NULL);
    CHECK_EQ(rd(0xC013), 0x2A);
    wr(0xC003, 0);
    CHECK_EQ(rd(0xC013), 0xAA);
    CHECK_EQ(rd(0xC040), 0x2A);
    boot(A2_IIPLUS, false);
    a2_set_float_bus(&m, fb_value, NULL);
    CHECK_EQ(rd(0xC040), 0x2A);
    CHECK_EQ(rd(0xC700), 0x2A);
}

TEST(a2_ramrd_ramwrt_select_aux)
{
    boot(A2_IIE, true);
    wr(0x2000, 0x01);
    wr(0xC005, 0);
    wr(0x2000, 0x02);
    CHECK_EQ(rd(0x2000), 0x01);
    wr(0xC003, 0);
    CHECK_EQ(rd(0x2000), 0x02);
    wr(0xC004, 0);
    wr(0xC002, 0);
    CHECK_EQ(rd(0x2000), 0x01);
    a2_flush(&m);
    CHECK_EQ(m.s.ram[0x2000], 0x01);
    CHECK_EQ(m.s.aux[0x2000], 0x02);
}

TEST(a2_80store_page2_text_page)
{
    boot(A2_IIE_ENH, true);
    wr(0xC001, 0);
    wr(0x0400, 0xA1);
    rd(0xC055);
    wr(0x0400, 0xA2);
    CHECK_EQ(rd(0x0400), 0xA2);
    CHECK_EQ(rd(0x0800), 0);
    wr(0x0800, 0xB1);
    rd(0xC054);
    CHECK_EQ(rd(0x0400), 0xA1);
    CHECK_EQ(rd(0x0800), 0xB1);
    a2_flush(&m);
    CHECK_EQ(m.s.aux[0x0400], 0xA2);
    CHECK_EQ(m.s.ram[0x0400], 0xA1);
    CHECK_EQ(m.s.ram[0x0800], 0xB1);
    rd(0xC055);
    wr(0x2000, 0xC1);
    CHECK_EQ(rd(0x2000), 0xC1);
    a2_flush(&m);
    CHECK_EQ(m.s.aux[0x2000], 0);
    rd(0xC057);
    rd(0xC054);
    wr(0x2000, 0xC2);
    rd(0xC055);
    wr(0x2000, 0xC3);
    a2_flush(&m);
    CHECK_EQ(m.s.ram[0x2000], 0xC2);
    CHECK_EQ(m.s.aux[0x2000], 0xC3);
}

TEST(a2_altzp_stack_and_zero_page)
{
    boot(A2_IIE, true);
    wr(0x0010, 0x11);
    wr(0x0150, 0x21);
    wr(0xC009, 0);
    CHECK_EQ(rd(0x0010), 0);
    wr(0x0010, 0x12);
    wr(0x0150, 0x22);
    CHECK_EQ(rd(0x0150), 0x22);
    wr(0xC008, 0);
    CHECK_EQ(rd(0x0010), 0x11);
    CHECK_EQ(rd(0x0150), 0x21);
    CHECK_EQ(rd(0x0200), 0);
}

TEST(a2_altzp_switches_the_language_card_ram)
{
    boot(A2_IIE, true);
    rd(0xC083);
    rd(0xC083);
    wr(0xE000, 0x77);
    wr(0xC009, 0);
    wr(0xE000, 0x88);
    CHECK_EQ(rd(0xE000), 0x88);
    wr(0xC008, 0);
    CHECK_EQ(rd(0xE000), 0x77);
}

TEST(a2_intcxrom_slotc3rom_and_cfff)
{
    boot(A2_IIE_ENH, true);
    a2_card c = {.rom = slot_rom, .xrom = slot_xrom};
    memset(slot_rom, 0x5A, sizeof slot_rom);
    memset(slot_xrom, 0x6B, sizeof slot_xrom);
    CHECK_EQ(a2_set_card(&m, 6, &c), 0);
    CHECK_EQ(rd(0xC600), 0x5A);
    wr(0xC007, 0);
    CHECK_EQ(rd(0xC600), 0x46);
    wr(0xC006, 0);
    CHECK_EQ(rd(0xC600), 0x5A);
    CHECK_EQ(rd(0xC300), 0x43);
    CHECK_EQ(rd(0xC800), 0x48);
    CHECK_EQ(rd(0xCFFF), 0x4F);
    CHECK_EQ(rd(0xC800), 0);
    CHECK_EQ(rd(0xC600), 0x5A);
    CHECK_EQ(rd(0xC800), 0x6B);
    rd(0xCFFF);
    CHECK_EQ(rd(0xC800), 0);
    wr(0xC00B, 0);
    CHECK_EQ(rd(0xC300), 0);
    CHECK_EQ(rd(0xC800), 0);
}

TEST(a2_c3_internal_rom_without_slotc3rom)
{
    boot(A2_IIE_ENH, true);
    CHECK_EQ(rd(0xC300), 0x43);
    CHECK_EQ(rd(0xC800), 0x48);
    wr(0xC00B, 0);
    CHECK_EQ(rd(0xC300), 0);
}

TEST(a2_keyboard_strobe)
{
    boot(A2_IIPLUS, false);
    CHECK_EQ(rd(0xC000) & 0x80, 0);
    a2_key_press(&m, 'a');
    CHECK_EQ(rd(0xC000), 0xC1);
    CHECK_EQ(rd(0xC000), 0xC1);
    rd(0xC010);
    CHECK_EQ(rd(0xC000), 0x41);
    a2_key_press(&m, '\r');
    CHECK_EQ(rd(0xC000), 0x8D);
    wr(0xC010, 0);
    CHECK_EQ(rd(0xC000) & 0x80, 0);
}

TEST(a2_iie_keyboard_any_key_down)
{
    boot(A2_IIE, true);
    a2_key_press(&m, 'a');
    CHECK_EQ(rd(0xC000), 0xE1);
    CHECK_EQ(rd(0xC010), 0xE1);
    CHECK_EQ(rd(0xC000), 0x61);
    a2_key_release(&m);
    CHECK_EQ(rd(0xC010) & 0x80, 0);
}

TEST(a2_buttons)
{
    boot(A2_IIE, true);
    CHECK_EQ(rd(0xC061) & 0x80, 0);
    a2_set_button(&m, 0, true);
    a2_set_button(&m, 2, true);
    CHECK(rd(0xC061) & 0x80);
    CHECK(!(rd(0xC062) & 0x80));
    CHECK(rd(0xC063) & 0x80);
    a2_set_button(&m, 0, false);
    CHECK(!(rd(0xC061) & 0x80));
}

TEST(a2_paddle_timing)
{
    boot(A2_IIPLUS, false);
    a2_set_paddle(&m, 0, 0);
    a2_set_paddle(&m, 1, 128);
    a2_set_paddle(&m, 2, 255);
    a2_read(&m, 0xC070, 1000);
    CHECK(!(a2_read(&m, 0xC064, 1000) & 0x80));
    CHECK(a2_read(&m, 0xC065, 1001) & 0x80);
    CHECK(a2_read(&m, 0xC065, 1000 + 1415) & 0x80);
    CHECK(!(a2_read(&m, 0xC065, 1000 + 1417) & 0x80));
    CHECK(a2_read(&m, 0xC066, 1000 + 2819) & 0x80);
    CHECK(!(a2_read(&m, 0xC066, 1000 + 2821) & 0x80));
    a2_read(&m, 0xC070, 9000);
    CHECK(a2_read(&m, 0xC065, 9001) & 0x80);
}

TEST(a2_vbl_timing)
{
    boot(A2_IIE, true);
    CHECK(a2_read(&m, 0xC019, 0) & 0x80);
    CHECK(a2_read(&m, 0xC019, 192 * 65 - 1) & 0x80);
    CHECK(!(a2_read(&m, 0xC019, 192 * 65) & 0x80));
    CHECK(!(a2_read(&m, 0xC019, 17029) & 0x80));
    CHECK(a2_read(&m, 0xC019, 17030) & 0x80);
    CHECK(a2_in_vbl(262 * 65 + 100) == false);
    CHECK_EQ(A2_FRAME_CYCLES, A2_LINE_CYCLES * A2_LINES);
}

TEST(a2_speaker_toggles_to_pcm)
{
    boot(A2_IIPLUS, false);
    int16_t out[64];
    uint64_t per = A2_CLOCK_HZ / 44100u;
    a2_read(&m, 0xC030, 0);
    CHECK_EQ(a2_audio_take(&m, 10 * per, out, 64), 9u);
    CHECK(out[3] > 7000);
    boot(A2_IIPLUS, false);
    for (uint64_t t = 0; t < 20 * per; t += per / 2)
        a2_read(&m, 0xC030, t);
    size_t n = a2_audio_take(&m, 20 * per, out, 64);
    CHECK(n >= 18);
    CHECK(out[5] > -3000 && out[5] < 3000);
    boot(A2_IIPLUS, false);
    CHECK_EQ(a2_audio_take(&m, 3 * per + 10, out, 64), 3u);
    CHECK(out[0] < -7000);
    CHECK_EQ(a2_audio_take(&m, 3 * per + 10, out, 64), 0u);
}

TEST(a2_cassette_toggles_are_recorded)
{
    boot(A2_IIPLUS, false);
    a2_read(&m, 0xC020, 100);
    a2_write(&m, 0xC020, 0, 250);
    uint64_t t[4];
    CHECK_EQ(a2_cassette_take(&m, t, 4), 2u);
    CHECK_EQ(t[0], 100u);
    CHECK_EQ(t[1], 250u);
    a2_set_cassette_in(&m, true);
    CHECK(rd(0xC060) & 0x80);
}

TEST(a2_annunciators_and_dhires)
{
    boot(A2_IIPLUS, false);
    rd(0xC059);
    CHECK(m.s.an[0]);
    rd(0xC05F);
    CHECK(m.s.an[3]);
    rd(0xC05E);
    CHECK(!m.s.an[3]);
    boot(A2_IIE_ENH, true);
    CHECK(m.s.an[3]);
    rd(0xC05E);
    CHECK(!m.s.dhires);
    CHECK(!m.s.an[3]);
    wr(0xC07E, 0);
    rd(0xC05E);
    CHECK(m.s.dhires);
    CHECK(!m.s.an[3]);
    rd(0xC05F);
    CHECK(!m.s.dhires);
    CHECK(rd(0xC07E) & 0x80);
    rd(0xC05E);
    CHECK(m.s.dhires);
    CHECK(rd(0xC07F) & 0x80);
    wr(0xC07F, 0);
    CHECK(!(rd(0xC07E) & 0x80));
}

static uint8_t card_read(void *user, unsigned reg, uint64_t now)
{
    (void)user;
    (void)now;
    card_last = reg;
    return (uint8_t)(0xA0u + reg);
}

static void card_write(void *user, unsigned reg, uint8_t v, uint64_t now)
{
    (void)user;
    (void)now;
    card_regs[reg] = v;
}

TEST(a2_slot_card_io)
{
    boot(A2_IIPLUS, false);
    a2_card c = {.io_read = card_read, .io_write = card_write};
    CHECK_EQ(a2_set_card(&m, 6, &c), 0);
    CHECK_EQ(rd(0xC0E3), 0xA3);
    CHECK_EQ(card_last, 3u);
    wr(0xC0EC, 0x5C);
    CHECK_EQ(card_regs[12], 0x5Cu);
    CHECK_EQ(rd(0xC0D0), 0);
    CHECK_EQ(a2_set_card(&m, 0, &c), -1);
    CHECK_EQ(a2_set_card(&m, 8, &c), -1);
}

TEST(a2_iic_rom_bank_switch)
{
    static uint8_t rom32[0x8000];
    for (size_t i = 0; i < sizeof rom32; i++)
        rom32[i] = (uint8_t)(i < 0x4000 ? 0x11 : 0x22);
    memset(&m, 0, sizeof m);
    a2_config cfg = {.model = A2_IIC, .rom = rom32, .rom_len = sizeof rom32};
    CHECK_EQ(a2_init(&m, &cfg, win), 0);
    CHECK_EQ(rd(0xD000), 0x11);
    CHECK_EQ(rd(0xC100), 0x11);
    rd(0xC028);
    CHECK_EQ(rd(0xD000), 0x22);
    rd(0xC028);
    CHECK_EQ(rd(0xD000), 0x11);
    CHECK(m.cfg.aux);
    CHECK_EQ(a2_set_card(&m, 4, NULL), -1);
}

TEST(a2_reset_clears_switches_and_keeps_ram)
{
    boot(A2_IIE_ENH, true);
    wr(0x3000, 0x42);
    wr(0xC005, 0);
    wr(0xC009, 0);
    rd(0xC083);
    rd(0xC083);
    a2_reset(&m);
    CHECK(!m.s.ramwrt && !m.s.altzp && !m.s.lc_read && !m.s.lc_write);
    CHECK_EQ(rd(0x3000), 0x42);
}

TEST(a2_code_source_follows_the_map)
{
    boot(A2_IIE, true);
    uint32_t off;
    CHECK_EQ(a2_code_source(&m, 0x0123, &off), A2_SRC_MAIN);
    CHECK_EQ(off, 0x123u);
    wr(0xC009, 0);
    CHECK_EQ(a2_code_source(&m, 0x0123, &off), A2_SRC_AUX);
    CHECK_EQ(a2_code_source(&m, 0xD123, &off), A2_SRC_ROM);
    CHECK_EQ(off, 0x1123u);
    rd(0xC080);
    CHECK_EQ(a2_code_source(&m, 0xD123, &off), A2_SRC_AUX_D2);
    CHECK_EQ(a2_code_source(&m, 0xC050, &off), A2_SRC_IO);
}

TEST(a2_save_restore_round_trip)
{
    static a2_state saved;
    boot(A2_IIE_ENH, true);
    wr(0x1000, 0x5A);
    wr(0xC005, 0);
    wr(0x1001, 0x5B);
    rd(0xC083);
    rd(0xC083);
    wr(0xD000, 0x66);
    a2_key_press(&m, 'Q');
    a2_read(&m, 0xC030, 500);
    a2_save(&m, &saved);
    wr(0xC004, 0);
    wr(0x1000, 0);
    rd(0xC081);
    wr(0xC00D, 0);
    a2_restore(&m, &saved);
    CHECK(m.s.ramwrt && m.s.lc_write && m.s.lc_read);
    CHECK_EQ(rd(0xD000), 0x66);
    CHECK_EQ(rd(0x1000), 0x5A);
    CHECK_EQ(rd(0xC000), 0xD1);
    CHECK_EQ(m.s.spk_count, 1u);
    a2_flush(&m);
    CHECK_EQ(m.s.aux[0x1001], 0x5B);
}

TEST(a2_load_ram_refreshes_the_window)
{
    boot(A2_IIE, true);
    static const uint8_t d[] = {1, 2, 3};
    a2_load_ram(&m, false, 0x0800, d, 3);
    CHECK_EQ(rd(0x0802), 3);
    a2_load_ram(&m, true, 0x0800, d, 2);
    wr(0xC003, 0);
    CHECK_EQ(rd(0x0801), 2);
}

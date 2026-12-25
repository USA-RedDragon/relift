/**
 * @file machine_test.c
 * @brief SAM Coupe paging (LMPR, HMPR, ROM0, ROM1, write protect, external
 * memory), keyboard and joysticks, line and frame interrupts and the status
 * port, contention wait states, the beeper and MIDI out.
 */
#include <stdlib.h>
#include <string.h>

#include "runner.h"
#include "sam.h"

static uint8_t rom[RL_SAM_ROM_SIZE];

static void fill_rom(void)
{
    for (size_t i = 0; i < sizeof rom; i++)
        rom[i] = (uint8_t)(i * 7 + 3);
}

static void mark_pages(rl_sam *m)
{
    for (unsigned p = 0; p < m->ram_pages; p++)
        for (unsigned o = 0; o < 4; o++)
            m->ram[(size_t)p * RL_SAM_PAGE + o * 0x1000u] = (uint8_t)(p * 4 + o);
}

TEST(lmpr_rom0_and_low_pages)
{
    fill_rom();
    rl_sam m;
    CHECK(rl_sam_init(&m, rom, sizeof rom, 0x40000, 0));
    mark_pages(&m);
    CHECK_EQ(rl_sam_read(&m, 0x0000, 1), rom[0]);
    CHECK_EQ(rl_sam_read(&m, 0x3FFF, 1), rom[0x3FFF]);
    CHECK_EQ(rl_sam_read(&m, 0x4000, 1), 1 * 4);
    rl_sam_write(&m, 0x0010, 0x55, 2);
    CHECK_EQ(rl_sam_read(&m, 0x0010, 2), rom[0x10]);
    rl_sam_out(&m, 0x00FA, RL_SAM_LMPR_RAM0 | 6, 3);
    CHECK_EQ(rl_sam_in(&m, 0x00FA, 3), RL_SAM_LMPR_RAM0 | 6);
    CHECK_EQ(rl_sam_read(&m, 0x0000, 4), 6 * 4);
    CHECK_EQ(rl_sam_read(&m, 0x1000, 4), 6 * 4 + 1);
    CHECK_EQ(rl_sam_read(&m, 0x4000, 4), 7 * 4);
    rl_sam_write(&m, 0x0010, 0x55, 5);
    CHECK_EQ(m.ram[6 * RL_SAM_PAGE + 0x10], 0x55);
    rl_sam_out(&m, 0x00FA, RL_SAM_LMPR_RAM0 | 15, 6);
    CHECK_EQ(rl_sam_read(&m, 0x0000, 6), 15 * 4);
    CHECK_EQ(rl_sam_read(&m, 0x4000, 6), 0);
    rl_sam_out(&m, 0x00FA, RL_SAM_LMPR_RAM0 | 17, 7);
    CHECK_EQ(rl_sam_read(&m, 0x0000, 7), 1 * 4);
    rl_sam_free(&m);
}

TEST(write_protect_covers_section_a_only)
{
    rl_sam m;
    CHECK(rl_sam_init(&m, NULL, 0, 0x80000, 0));
    rl_sam_out(&m, 0x00FA, RL_SAM_LMPR_RAM0 | RL_SAM_LMPR_WPRAM | 2, 1);
    rl_sam_write(&m, 0x0100, 0xAA, 2);
    rl_sam_write(&m, 0x4100, 0xBB, 2);
    CHECK_EQ(rl_sam_read(&m, 0x0100, 3), 0);
    CHECK_EQ(rl_sam_read(&m, 0x4100, 3), 0xBB);
    CHECK_EQ(m.ram[3 * RL_SAM_PAGE + 0x100], 0xBB);
    rl_sam_out(&m, 0x00FA, RL_SAM_LMPR_RAM0 | 2, 4);
    rl_sam_write(&m, 0x0100, 0xAA, 5);
    CHECK_EQ(m.ram[2 * RL_SAM_PAGE + 0x100], 0xAA);
    rl_sam_out(&m, 0x00FA, RL_SAM_LMPR_RAM0 | 20, 6);
    rl_sam_write(&m, 0x0000, 0x21, 7);
    CHECK_EQ(m.ram[20 * RL_SAM_PAGE], 0x21);
    rl_sam_out(&m, 0x00FA, 0, 9);
    CHECK_EQ(rl_sam_read(&m, 0x0000, 9), 0xFF);
    rl_sam_free(&m);
}

TEST(hmpr_high_pages_and_rom1)
{
    fill_rom();
    rl_sam m;
    CHECK(rl_sam_init(&m, rom, sizeof rom, 0x40000, 0));
    mark_pages(&m);
    CHECK_EQ(rl_sam_read(&m, 0x8000, 1), 0);
    CHECK_EQ(rl_sam_read(&m, 0xC000, 1), 4);
    rl_sam_out(&m, 0x00FB, 2, 2);
    CHECK_EQ(rl_sam_in(&m, 0x00FB, 2), 2);
    CHECK_EQ(rl_sam_read(&m, 0x8000, 3), 2 * 4);
    CHECK_EQ(rl_sam_read(&m, 0xB000, 3), 2 * 4 + 3);
    CHECK_EQ(rl_sam_read(&m, 0xC000, 3), 3 * 4);
    rl_sam_out(&m, 0x00FA, RL_SAM_LMPR_ROM1, 4);
    CHECK_EQ(rl_sam_read(&m, 0x0000, 4), rom[0]);
    CHECK_EQ(rl_sam_read(&m, 0xC000, 4), rom[0x4000]);
    CHECK_EQ(rl_sam_read(&m, 0xFFFF, 4), rom[0x7FFF]);
    CHECK_EQ(rl_sam_read(&m, 0x8000, 4), 2 * 4);
    rl_sam_write(&m, 0xC000, 0x77, 5);
    CHECK_EQ(m.ram[3 * RL_SAM_PAGE], 3 * 4);
    rl_sam_out(&m, 0x00FB, 0x60 | 15, 6);
    CHECK_EQ(rl_sam_read(&m, 0x8000, 6), 15 * 4);
    rl_sam_out(&m, 0x00FA, 0, 7);
    CHECK_EQ(rl_sam_read(&m, 0xC000, 7), 0);
    rl_sam_free(&m);
}

TEST(external_memory_through_hmpr_bit7)
{
    rl_sam m;
    CHECK(rl_sam_init(&m, NULL, 0, 0x40000, 0x100000));
    CHECK_EQ(m.ext_pages, 64u);
    m.ram[2 * RL_SAM_PAGE] = 0x22;
    rl_sam_out(&m, 0x0080, 5, 1);
    rl_sam_out(&m, 0x0081, 63, 1);
    rl_sam_out(&m, 0x00FB, RL_SAM_HMPR_MCNTRL | 2, 2);
    rl_sam_write(&m, 0x8000, 0x5A, 3);
    rl_sam_write(&m, 0xFFFF, 0xA5, 3);
    CHECK_EQ(m.ext[5 * RL_SAM_PAGE], 0x5A);
    CHECK_EQ(m.ext[63 * RL_SAM_PAGE + 0x3FFF], 0xA5);
    CHECK_EQ(rl_sam_read(&m, 0x8000, 4), 0x5A);
    CHECK_EQ(rl_sam_mem_wait(&m, 0x8000, 1), 0u);
    rl_sam_out(&m, 0x0080, 70, 5);
    CHECK_EQ(rl_sam_read(&m, 0x8000, 5), 0xFF);
    rl_sam_out(&m, 0x00FB, 2, 6);
    CHECK_EQ(rl_sam_read(&m, 0x8000, 6), 0x22);
    rl_sam_free(&m);
    CHECK(!rl_sam_init(&m, NULL, 0, 0x30000, 0));
    CHECK(!rl_sam_init(&m, NULL, 0, 0x40000, 0x401000));
}

TEST(keyboard_rows_and_joysticks)
{
    rl_sam m;
    CHECK(rl_sam_init(&m, NULL, 0, 0x40000, 0));
    CHECK_EQ(rl_sam_in(&m, 0x00FE, 1) & 0x1F, 0x1F);
    rl_sam_key(&m, RL_SAM_KEY_Z, true);
    rl_sam_key(&m, RL_SAM_KEY_F2, true);
    rl_sam_key(&m, RL_SAM_KEY_P, true);
    rl_sam_key(&m, RL_SAM_KEY_SPACE, true);
    rl_sam_key(&m, RL_SAM_KEY_EDIT, true);
    rl_sam_key(&m, RL_SAM_KEY_LEFT, true);
    CHECK_EQ(rl_sam_in(&m, 0xFEFE, 2) & 0x1F, 0x1D);
    CHECK_EQ(rl_sam_in(&m, 0xFEF9, 2) & 0xE0, 0xA0);
    CHECK_EQ(rl_sam_in(&m, 0xDFFE, 2) & 0x1F, 0x1E);
    CHECK_EQ(rl_sam_in(&m, 0x7FFE, 2) & 0x1F, 0x1E);
    CHECK_EQ(rl_sam_in(&m, 0xBFF9, 2) & 0xE0, 0x60);
    CHECK_EQ(rl_sam_in(&m, 0x7EFE, 2) & 0x1F, 0x1C);
    CHECK_EQ(rl_sam_in(&m, 0xFDFE, 2) & 0x1F, 0x1F);
    CHECK_EQ(rl_sam_in(&m, 0xFFFE, 2) & 0x1F, 0x17);
    rl_sam_key(&m, RL_SAM_KEY_Z, false);
    CHECK_EQ(rl_sam_in(&m, 0xFEFE, 3) & 0x1F, 0x1F);
    rl_sam_joystick(&m, 0, RL_SAM_JOY_LEFT | RL_SAM_JOY_FIRE);
    CHECK_EQ(rl_sam_in(&m, 0xEFFE, 4) & 0x1F, 0x0E);
    rl_sam_joystick(&m, 1, RL_SAM_JOY_UP);
    CHECK_EQ(rl_sam_in(&m, 0xF7FE, 4) & 0x1F, 0x17);
    CHECK_EQ(rl_sam_in(&m, 0xFBFE, 4) & 0x1F, 0x1F);
    rl_sam_free(&m);
}

TEST(frame_and_line_interrupts_on_status)
{
    rl_sam m;
    CHECK(rl_sam_init(&m, NULL, 0, 0x40000, 0));
    uint64_t frame = RL_SAM_FRAME_INT_AT;
    CHECK_EQ(frame, 243u * RL_SAM_LINE_T + 256u);
    CHECK_EQ(RL_SAM_FRAME_T - frame, 68u * RL_SAM_LINE_T + 128u);
    CHECK_EQ(rl_sam_status(&m, 0), 0x1F);
    CHECK(!rl_sam_int(&m, frame - 1));
    CHECK_EQ(rl_sam_status(&m, frame), 0x1F & ~RL_SAM_STATUS_FRAME);
    CHECK_EQ(rl_sam_in(&m, 0xFFF9, frame + 5) & 0x1F, 0x1F & ~RL_SAM_STATUS_FRAME);
    CHECK(rl_sam_int(&m, frame + RL_SAM_INT_T - 1));
    CHECK(!rl_sam_int(&m, frame + RL_SAM_INT_T));
    CHECK_EQ(rl_sam_next_event(&m, 10), frame);
    CHECK_EQ(rl_sam_next_event(&m, frame), frame + RL_SAM_INT_T);
    CHECK_EQ(rl_sam_next_event(&m, frame + RL_SAM_INT_T), frame + RL_SAM_FRAME_T);

    rl_sam_out(&m, 0x00F9, 100, 20);
    uint64_t line = 99u * RL_SAM_LINE_T + 256u;
    CHECK_EQ(rl_sam_next_event(&m, 20), line);
    CHECK(!rl_sam_int(&m, line - 1));
    CHECK_EQ(rl_sam_status(&m, line), 0x1F & ~RL_SAM_STATUS_LINE);
    CHECK_EQ(rl_sam_status(&m, line + RL_SAM_FRAME_T + 3), 0x1F & ~RL_SAM_STATUS_LINE);
    CHECK_EQ(rl_sam_status(&m, line + RL_SAM_INT_T), 0x1F);

    rl_sam_out(&m, 0x00F9, 0, 30);
    uint64_t l0 = 311u * RL_SAM_LINE_T + 256u;
    CHECK_EQ(rl_sam_status(&m, l0), 0x1F & ~RL_SAM_STATUS_LINE);
    CHECK_EQ(rl_sam_status(&m, l0 + RL_SAM_FRAME_T + 10), 0x1F & ~RL_SAM_STATUS_LINE);
    CHECK_EQ(rl_sam_status(&m, RL_SAM_FRAME_T + 10), 0x1F);
    rl_sam_out(&m, 0x00FA, 0x25, 35);
    rl_sam_out(&m, 0x00FE, 0x07, 35);
    rl_sam_reset(&m, 0);
    CHECK_EQ(m.line_int, 0);
    CHECK_EQ(m.lmpr, 0);
    CHECK_EQ(m.border, 0);
    rl_sam_out(&m, 0x00F9, 200, 40);
    CHECK_EQ(rl_sam_status(&m, l0), 0x1F);
    CHECK_EQ(rl_sam_status(&m, 199u * RL_SAM_LINE_T + 256u), 0x1F);
    rl_sam_free(&m);
}

TEST(hpen_lpen_follow_the_beam)
{
    rl_sam m;
    CHECK(rl_sam_init(&m, NULL, 0, 0x40000, 0));
    uint64_t t = 37u * RL_SAM_LINE_T + 101u;
    CHECK_EQ(rl_sam_in(&m, 0x01F8, t), 37);
    CHECK_EQ(rl_sam_in(&m, 0x00F8, t), 100);
    CHECK_EQ(rl_sam_in(&m, 0x01F8, 37u * RL_SAM_LINE_T + 255u), 37);
    CHECK_EQ(rl_sam_in(&m, 0x01F8, 37u * RL_SAM_LINE_T + 256u), 38);
    CHECK_EQ(rl_sam_in(&m, 0x00F8, 37u * RL_SAM_LINE_T + 256u), 0);
    CHECK_EQ(rl_sam_in(&m, 0x01F8, 191u * RL_SAM_LINE_T + 260u), 192);
    CHECK_EQ(rl_sam_in(&m, 0x01F8, 250u * RL_SAM_LINE_T), 192);
    CHECK_EQ(rl_sam_in(&m, 0x01F8, 311u * RL_SAM_LINE_T + 300u), 192);
    rl_sam_out(&m, 0x00FE, 0x03, 2u * RL_SAM_FRAME_T);
    CHECK_EQ(rl_sam_in(&m, 0x00F8, 2u * RL_SAM_FRAME_T + 250u * RL_SAM_LINE_T), 1);
    rl_sam_out(&m, 0x00FC, 0x60, 2u * RL_SAM_FRAME_T);
    rl_sam_out(&m, 0x00FE, 0x83, 2u * RL_SAM_FRAME_T);
    CHECK_EQ(rl_sam_in(&m, 0x01F8, 2u * RL_SAM_FRAME_T + 20u * RL_SAM_LINE_T), 192);
    CHECK_EQ(rl_sam_in(&m, 0x00F8, 2u * RL_SAM_FRAME_T + 20u * RL_SAM_LINE_T + 40u), 1);
    CHECK_EQ(rl_sam_in(&m, 0x00FE, 2u * RL_SAM_FRAME_T) & 0xE0, 0xC0);
    CHECK_EQ(rl_sam_in(&m, 0x00FC, 2u * RL_SAM_FRAME_T), 0xE0);
    rl_sam_free(&m);
}

TEST(contention_wait_states)
{
    fill_rom();
    rl_sam m;
    CHECK(rl_sam_init(&m, rom, sizeof rom, 0x40000, 0));
    rl_sam_out(&m, 0x00FC, 0x20, 0);
    uint64_t screen = 10u * RL_SAM_LINE_T + 16u;
    CHECK_EQ(rl_sam_mem_wait(&m, 0x4000, screen), 3u);
    CHECK_EQ(rl_sam_mem_wait(&m, 0x4000, screen + 3), 0u);
    CHECK_EQ(rl_sam_mem_wait(&m, 0x4000, screen + 4), 7u);
    CHECK_EQ(rl_sam_mem_wait(&m, 0x0000, screen + 4), 0u);
    uint64_t border = 10u * RL_SAM_LINE_T + 300u;
    CHECK_EQ(rl_sam_mem_wait(&m, 0x4000, border), 3u);
    CHECK_EQ(rl_sam_mem_wait(&m, 0x4000, border + 3), 0u);
    CHECK_EQ(rl_sam_mem_wait(&m, 0x4000, 9u * RL_SAM_LINE_T + 377u), 2u);
    CHECK_EQ(rl_sam_mem_wait(&m, 0x4000, 9u * RL_SAM_LINE_T + 378u), 1u);
    CHECK_EQ(rl_sam_mem_wait(&m, 0x4000, 10u * RL_SAM_LINE_T + 244u), 7u);
    CHECK_EQ(rl_sam_mem_wait(&m, 0x4000, 10u * RL_SAM_LINE_T + 252u), 3u);
    CHECK_EQ(rl_sam_mem_wait(&m, 0x4000, 311u * RL_SAM_LINE_T + 378u), 1u);
    CHECK_EQ(rl_sam_mem_wait(&m, 0x4000, 191u * RL_SAM_LINE_T + 380u), 3u);
    CHECK_EQ(rl_sam_mem_wait(&m, 0x8000, 200u * RL_SAM_LINE_T + 4u), 3u);
    CHECK_EQ(rl_sam_mem_wait(&m, 0x8000, 200u * RL_SAM_LINE_T + 5u), 2u);
    CHECK_EQ(rl_sam_io_wait(&m, 0x00FE, border + 1), 5u);
    CHECK_EQ(rl_sam_io_wait(&m, 0x00FE, screen + 6), 4u);
    CHECK_EQ(rl_sam_io_wait(&m, 0x00E0, screen + 1), 0u);
    rl_sam_out(&m, 0x00FC, 0x00, 1);
    CHECK_EQ(rl_sam_mem_wait(&m, 0x8000, 200u * RL_SAM_LINE_T + 5u), 6u);
    CHECK_EQ(rl_sam_mem_wait(&m, 0x8000, 200u * RL_SAM_LINE_T + 69u), 2u);
    rl_sam_out(&m, 0x00FE, RL_SAM_BORDER_SOFF, 1);
    CHECK_EQ(rl_sam_mem_wait(&m, 0x4000, screen + 4), 7u);
    rl_sam_out(&m, 0x00FC, 0x60, 2);
    CHECK_EQ(rl_sam_mem_wait(&m, 0x4000, screen + 4), 3u);
    CHECK_EQ(rl_sam_in(&m, 0x00FE, 3) & 0x80, 0x80);
    rl_sam_free(&m);
}

static int beep_levels[8];
static uint64_t beep_at[8];
static unsigned beeps;

static void on_beep(void *user, uint64_t cycle, int level)
{
    (void)user;
    if (beeps < 8) {
        beep_levels[beeps] = level;
        beep_at[beeps] = cycle;
    }
    beeps++;
}

static uint8_t midi_got;
static uint64_t midi_at;

static void on_midi(void *user, uint64_t cycle, uint8_t byte)
{
    (void)user;
    midi_got = byte;
    midi_at = cycle;
}

TEST(beeper_and_midi_out)
{
    rl_sam m;
    CHECK(rl_sam_init(&m, NULL, 0, 0x40000, 0));
    rl_sam_set_beeper(&m, on_beep, NULL);
    beeps = 0;
    rl_sam_out(&m, 0x00FE, RL_SAM_BORDER_BEEP | 3, 100);
    rl_sam_out(&m, 0x00FE, RL_SAM_BORDER_BEEP | 5, 200);
    rl_sam_out(&m, 0x00FE, 5, 300);
    CHECK_EQ(beeps, 2u);
    CHECK_EQ(beep_levels[0], 1);
    CHECK_EQ(beep_at[0], 100u);
    CHECK_EQ(beep_levels[1], 0);
    CHECK_EQ(beep_at[1], 300u);

    rl_sam_set_midi(&m, on_midi, NULL);
    rl_sam_out(&m, 0x00FD, 0x90, 1000);
    CHECK_EQ(rl_sam_in(&m, 0x00F8, 1001) & 2, 2);
    CHECK_EQ(rl_sam_next_event(&m, 1001), 1000u + RL_SAM_MIDI_T);
    CHECK_EQ(rl_sam_status(&m, 1000 + RL_SAM_MIDI_T), 0x1F & ~RL_SAM_STATUS_MIDIOUT);
    CHECK_EQ(midi_got, 0x90);
    CHECK_EQ(midi_at, 1000u + RL_SAM_MIDI_T);
    CHECK_EQ(rl_sam_in(&m, 0x00F8, 1000 + RL_SAM_MIDI_T) & 2, 0);
    CHECK_EQ(rl_sam_status(&m, 1000 + RL_SAM_MIDI_T + RL_SAM_INT_T), 0x1F);
    rl_sam_midi_receive(&m, 0x3C, 9000);
    CHECK_EQ(rl_sam_status(&m, 9000), 0x1F & ~RL_SAM_STATUS_MIDIIN);
    CHECK(rl_sam_int(&m, 9001));
    CHECK_EQ(rl_sam_next_event(&m, 9001), 9000u + RL_SAM_INT_T);
    CHECK_EQ(rl_sam_in(&m, 0x00FD, 9002), 0x3C);
    CHECK(!rl_sam_int(&m, 9000 + RL_SAM_INT_T));
    rl_sam_free(&m);
}

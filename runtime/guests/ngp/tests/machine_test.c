/**
 * @file machine_test.c
 * @brief The Neo Geo Pocket machine without a CPU: the memory map, the
 * cartridge flash commands and save blocks, the 8-bit timers with the
 * prescaler and TO3, the interrupt sources with their levels, triggers and
 * acknowledgement, the ADC, the RTC, the watchdog, the joypad, the raster
 * lines from the video chip and the Z80 side's comm handshake with a model
 * Z80.
 */
#include "runner.h"
#include "ngp.h"

#include <stdlib.h>
#include <string.h>

static uint8_t *mem;
static ngp m;
static int irq_calls;

static void count_irq(void *user)
{
    (void)user;
    irq_calls++;
}

static uint8_t *cart(size_t len)
{
    uint8_t *rom = malloc(len);
    for (size_t i = 0; i < len; i++)
        rom[i] = (uint8_t)(i * 7u + 3u);
    memcpy(rom, " LICENSED BY SNK CORPORATION", 28);
    rom[0x1C] = 0x40;
    rom[0x1D] = 0x00;
    rom[0x1E] = 0x20;
    rom[0x23] = 0x10;
    return rom;
}

static void power(size_t len)
{
    if (!mem)
        mem = malloc(NGP_MEM_SIZE);
    uint8_t *rom = len ? cart(len) : NULL;
    ngp_config cfg = {.color = true, .rom = rom, .rom_len = len, .clock = {0x26, 0x12, 0x24, 0x23, 0x59, 0x58, 4}};
    ngp_init(&m, mem, &cfg);
    free(rom);
    m.on_irq = count_irq;
    irq_calls = 0;
}

static void cmd(unsigned chip, uint32_t addr, uint8_t data)
{
    ngp_bus_write(&m, (chip ? NGP_CART1_BASE : NGP_CART0_BASE) + addr, data, m.now, false);
}

static void unlock(unsigned chip)
{
    cmd(chip, 0x5555, 0xAA);
    cmd(chip, 0x2AAA, 0x55);
}

static int pending_vector(uint8_t vector)
{
    ngp_request r[32];
    unsigned n = ngp_pending(&m, r, 32);
    for (unsigned i = 0; i < n; i++)
        if (r[i].vector == vector)
            return (int)r[i].level + 1;
    return 0;
}

TEST(map_classes_device_and_memory_ranges)
{
    CHECK(ngp_is_device(0x00, false) && ngp_is_device(0xFF, true));
    CHECK(!ngp_is_device(0x100, false));
    CHECK(!ngp_is_device(0x4000, true) && !ngp_is_device(0x6FFF, true));
    CHECK(!ngp_is_device(0x7000, true) && !ngp_is_device(0x7FFF, false));
    CHECK(ngp_is_device(0x8000, false) && ngp_is_device(0xBFFF, true));
    CHECK(!ngp_is_device(0xC000, false));
    CHECK(!ngp_is_device(0x200000, false) && ngp_is_device(0x200000, true));
    CHECK(!ngp_is_device(0x9FFFFF, false) && ngp_is_device(0x9FFFFF, true));
    CHECK(!ngp_is_device(0xA00000, true));
    CHECK(!ngp_is_device(0xFF0000, false) && ngp_is_device(0xFFFFFF, true));
}

TEST(init_places_the_cartridge_in_both_chip_windows)
{
    power(0x280000);
    CHECK_EQ(m.flash[0].size, 0x200000);
    CHECK_EQ(m.flash[1].size, 0x80000);
    CHECK_EQ(m.flash[0].device, 0x2F);
    CHECK_EQ(m.flash[1].device, 0xAB);
    CHECK_EQ(mem[NGP_CART0_BASE + 0x1C], 0x40);
    CHECK_EQ(mem[NGP_CART1_BASE + 5], (uint8_t)((0x200005u * 7u + 3u)));
    CHECK_EQ(m.flash[0].count, 35);
    CHECK_EQ(m.flash[1].count, 11);
    CHECK_EQ(m.flash[0].blocks[31].offset, 0x1F0000);
    CHECK_EQ(m.flash[0].blocks[31].length, 0x8000);
    CHECK_EQ(m.flash[0].blocks[34].offset, 0x1FC000);
    CHECK_EQ(m.flash[0].blocks[34].length, 0x4000);
    uint8_t big = 0;
    ngp_config too = {.rom = &big, .rom_len = 0x400001};
    CHECK_EQ(ngp_init(&m, mem, &too), -1);
}

TEST(a_small_cart_is_a_4mbit_chip)
{
    power(0x1000);
    CHECK_EQ(m.flash[0].size, 0x80000);
    CHECK_EQ(m.flash[0].device, 0xAB);
    CHECK_EQ(m.flash[0].count, 11);
    CHECK(m.flash[1].rom == NULL);
    CHECK_EQ(mem[NGP_CART0_BASE + 0x1000], 0xFF);
}

TEST(flash_reads_ids_and_returns_to_read_mode)
{
    power(0x80000);
    uint8_t b0 = mem[NGP_CART0_BASE];
    unlock(0);
    cmd(0, 0x5555, 0x90);
    CHECK_EQ(m.flash[0].mode, NGP_FLASH_READ_ID);
    CHECK_EQ(mem[NGP_CART0_BASE + 0], 0x98);
    CHECK_EQ(mem[NGP_CART0_BASE + 1], 0xAB);
    CHECK_EQ(mem[NGP_CART0_BASE + 2], 0x02);
    CHECK_EQ(mem[NGP_CART0_BASE + 3], 0x80);
    CHECK_EQ(ngp_flash_read(&m.flash[0], 0x4001), 0xAB);
    CHECK_EQ(ngp_flash_read(&m.flash[0], 0x4005), 0xFF);
    cmd(0, 0, 0xF0);
    CHECK_EQ(m.flash[0].mode, NGP_FLASH_READ);
    CHECK_EQ(mem[NGP_CART0_BASE], b0);
}

TEST(flash_program_only_clears_bits_and_marks_its_block)
{
    power(0x80000);
    uint32_t at = 0x12345;
    uint8_t before = mem[NGP_CART0_BASE + at];
    unlock(0);
    cmd(0, 0x5555, 0xA0);
    cmd(0, at, 0x0F);
    CHECK_EQ(mem[NGP_CART0_BASE + at], before & 0x0F);
    CHECK_EQ(m.flash[0].mode, NGP_FLASH_READ);
    CHECK(m.flash[0].blocks[1].dirty);
    CHECK(!m.flash[0].blocks[0].dirty);
    cmd(0, at, 0x00);
    CHECK_EQ(mem[NGP_CART0_BASE + at], before & 0x0F);
    uint8_t chips[4], blocks[4];
    CHECK_EQ(ngp_save_blocks(&m, chips, blocks, 4), 1);
    CHECK_EQ(chips[0], 0);
    CHECK_EQ(blocks[0], 1);
}

TEST(flash_sector_erase_and_chip_erase)
{
    power(0x80000);
    unlock(0);
    cmd(0, 0x5555, 0x80);
    unlock(0);
    cmd(0, 0x71234, 0x30);
    for (uint32_t i = 0x70000; i < 0x78000; i++)
        CHECK_EQ(mem[NGP_CART0_BASE + i], 0xFF);
    CHECK(mem[NGP_CART0_BASE + 0x6FFFF] != 0xFF || mem[NGP_CART0_BASE + 0x6FFFE] != 0xFF);
    CHECK_EQ(m.flash[0].erases, 1);
    unlock(0);
    cmd(0, 0x5555, 0x80);
    unlock(0);
    cmd(0, 0x5555, 0x10);
    for (uint32_t i = 0; i < 0x80000; i += 0x101)
        CHECK_EQ(mem[NGP_CART0_BASE + i], 0xFF);
    CHECK_EQ(m.flash[0].erases, 1 + m.flash[0].count);
}

TEST(flash_protect_blocks_later_programs_and_erases)
{
    power(0x80000);
    unlock(0);
    cmd(0, 0x5555, 0x9A);
    unlock(0);
    cmd(0, 0x10000, 0x9A);
    CHECK(!m.flash[0].blocks[1].writable);
    uint8_t before = mem[NGP_CART0_BASE + 0x10010];
    unlock(0);
    cmd(0, 0x5555, 0xA0);
    cmd(0, 0x10010, 0x00);
    CHECK_EQ(mem[NGP_CART0_BASE + 0x10010], before);
    unlock(0);
    cmd(0, 0x5555, 0x80);
    unlock(0);
    cmd(0, 0x10000, 0x30);
    CHECK_EQ(mem[NGP_CART0_BASE + 0x10010], before);
}

TEST(flash_a_wrong_step_resets_the_sequence)
{
    power(0x80000);
    uint8_t before = mem[NGP_CART0_BASE + 0x100];
    cmd(0, 0x5555, 0xAA);
    cmd(0, 0x2AAB, 0x55);
    CHECK_EQ(m.flash[0].index, 0);
    cmd(0, 0x5555, 0xA0);
    cmd(0, 0x100, 0x00);
    CHECK_EQ(mem[NGP_CART0_BASE + 0x100], before);
    unlock(1);
    CHECK_EQ(m.flash[0].index, 0);
}

TEST(flash_save_image_holds_both_chips)
{
    power(0x300000);
    unlock(1);
    cmd(1, 0x5555, 0xA0);
    cmd(1, 0x40, 0x00);
    size_t n = ngp_save_image(&m, NULL, 0);
    CHECK_EQ(n, 0x300000);
    uint8_t *img = malloc(n);
    ngp_save_image(&m, img, n);
    CHECK_EQ(img[0x1C], 0x40);
    CHECK_EQ(img[0x200040], 0x00);
    uint8_t chips[2], blocks[2];
    CHECK_EQ(ngp_save_blocks(&m, chips, blocks, 2), 1);
    CHECK_EQ(chips[0], 1);
    ngp_save_clean(&m);
    CHECK_EQ(ngp_save_blocks(&m, chips, blocks, 2), 0);
    free(img);
}

TEST(work_ram_and_shared_ram_are_plain_memory)
{
    power(0x1000);
    ngp_bus_write(&m, 0x4000, 0x12, 0, false);
    CHECK_EQ(mem[0x4000], 0x12);
    ngp_bus_write(&m, 0x7000, 0x34, 0, false);
    CHECK_EQ(ngp_z80_read(&m, 0x0000, 0), 0x34);
    ngp_z80_write(&m, 0x0FFF, 0x56, 0);
    CHECK_EQ(mem[0x7FFF], 0x56);
    ngp_bus_write(&m, 0xFF1000, 0x99, 0, false);
    CHECK_EQ(mem[0xFF1000], 0);
}

TEST(timer0_counts_t1_ticks_and_raises_intt0_at_its_compare)
{
    power(0);
    ngp_io_write(&m, 0x22, 4, 0);
    ngp_io_write(&m, 0x24, 0x01, 0);
    ngp_io_write(&m, 0x73, 0x03, 0);
    ngp_io_write(&m, 0x20, 0x81, 0);
    ngp_catch_up(&m, 4 * 128 - 1);
    CHECK_EQ(m.t[0].counter, 3);
    CHECK(!m.ints[NGP_INTT0].pending);
    CHECK_EQ(ngp_next_event(&m), 4 * 128);
    ngp_catch_up(&m, 4 * 128);
    CHECK(m.ints[NGP_INTT0].pending);
    CHECK_EQ(m.t[0].counter, 0);
    CHECK_EQ(pending_vector(0x40), 4);
    CHECK_EQ(ngp_io_read(&m, 0x73, 4 * 128), 0x08);
    ngp_ack(&m, 0x40);
    CHECK(!m.ints[NGP_INTT0].pending);
}

TEST(timer_prescaler_rates)
{
    power(0);
    ngp_io_write(&m, 0x22, 1, 0);
    ngp_io_write(&m, 0x23, 1, 0);
    ngp_io_write(&m, 0x24, 0x02 | 0x02 << 2, 0);
    ngp_io_write(&m, 0x20, 0x83, 0);
    ngp_catch_up(&m, 511);
    CHECK(!m.ints[NGP_INTT0].pending);
    ngp_catch_up(&m, 512);
    CHECK(m.ints[NGP_INTT0].pending);
    ngp_catch_up(&m, 2047);
    CHECK(!m.ints[NGP_INTT1].pending);
    ngp_catch_up(&m, 2048);
    CHECK(m.ints[NGP_INTT1].pending);
}

TEST(timer0_counts_hblank_from_the_video_chip)
{
    power(0);
    ngp_io_write(&m, 0x22, 2, 0);
    ngp_io_write(&m, 0x24, 0x00, 0);
    ngp_io_write(&m, 0x20, 0x01, 0);
    ngp_bus_write(&m, 0x8000, 0x40, 0, true);
    ngp_catch_up(&m, NGP_KGE_LINE_CLOCKS * 2 + 10);
    CHECK(m.ints[NGP_INTT0].pending);
    CHECK_EQ(m.t[0].counter, 0);
}

TEST(timer3_drives_to3_and_the_z80_irq)
{
    power(0);
    ngp_io_write(&m, 0x26, 1, 0);
    ngp_io_write(&m, 0x27, 2, 0);
    ngp_io_write(&m, 0x28, 0x01 << 2, 0);
    ngp_io_write(&m, 0x25, 0x30 | 0x80, 0);
    ngp_io_write(&m, 0x20, 0x8C, 0);
    CHECK(!m.to3);
    ngp_catch_up(&m, 128);
    CHECK(!m.ints[NGP_INTT3].pending);
    ngp_catch_up(&m, 256);
    CHECK(m.ints[NGP_INTT3].pending);
    CHECK(m.to3);
    CHECK(m.z80_irq);
    ngp_z80_out(&m, 0xFF, 0, 300);
    CHECK(!m.z80_irq);
}

TEST(trun_off_clears_the_counter_and_stops_the_prescaler)
{
    power(0);
    ngp_io_write(&m, 0x22, 200, 0);
    ngp_io_write(&m, 0x24, 0x01, 0);
    ngp_io_write(&m, 0x20, 0x81, 0);
    ngp_catch_up(&m, 128 * 5);
    CHECK_EQ(m.t[0].counter, 5);
    ngp_io_write(&m, 0x20, 0x00, 128 * 5);
    CHECK_EQ(m.t[0].counter, 0);
    CHECK_EQ(m.prescaler, 0);
    CHECK_EQ(ngp_io_read(&m, 0x20, 128 * 5), 0x00);
}

TEST(interrupt_levels_come_from_inte_registers)
{
    power(0);
    ngp_io_write(&m, 0x71, 0x64, 0);
    CHECK_EQ(m.ints[NGP_INT4].priority, 4);
    CHECK_EQ(m.ints[NGP_INT5].priority, 6);
    ngp_int_set(&m, NGP_INT5, true);
    CHECK(m.ints[NGP_INT5].pending);
    CHECK_EQ(ngp_io_read(&m, 0x71, 0), 0x80);
    CHECK_EQ(pending_vector(0x30), 7);
    ngp_io_write(&m, 0x71, 0x64, 0);
    CHECK(!m.ints[NGP_INT5].pending);
    CHECK(irq_calls > 0);
}

TEST(interrupt_order_is_ares_poll_order_with_nmi_last)
{
    power(0);
    ngp_io_write(&m, 0x73, 0x33, 0);
    ngp_int_trigger(&m, NGP_INTT0);
    ngp_int_trigger(&m, NGP_INTT1);
    ngp_io_write(&m, 0xB3, 0x04, 0);
    ngp_power_button(&m, true, 0);
    ngp_request r[8];
    unsigned n = ngp_pending(&m, r, 8);
    CHECK_EQ(n, 3);
    CHECK_EQ(r[0].vector, 0x44);
    CHECK_EQ(r[1].vector, 0x40);
    CHECK_EQ(r[2].vector, 0x20);
    CHECK(r[2].nmi);
    CHECK(!r[0].nmi);
}

TEST(int4_is_rising_edge_until_t4mod_picks_the_falling_edge)
{
    power(0);
    ngp_catch_up(&m, (uint64_t)NGP_KGE_LINE_CLOCKS * 152 + 1);
    CHECK(!m.ints[NGP_INT4].pending);
    ngp_catch_up(&m, (uint64_t)NGP_KGE_LINE_CLOCKS * 199 + 1);
    CHECK(m.ints[NGP_INT4].pending);
}

TEST(int4_is_falling_edge_triggered_by_vblank)
{
    power(0);
    ngp_io_write(&m, 0x38, 0x30, 0);
    CHECK_EQ(ngp_io_read(&m, 0x38, 0), 0x30);
    ngp_catch_up(&m, (uint64_t)NGP_KGE_LINE_CLOCKS * 152 + 1);
    CHECK(m.ints[NGP_INT4].pending);
    ngp_ack(&m, 0x2C);
    CHECK(!m.ints[NGP_INT4].pending);
    ngp_catch_up(&m, (uint64_t)NGP_KGE_LINE_CLOCKS * 199 * 2);
    CHECK(m.ints[NGP_INT4].pending);
    CHECK_EQ(m.frames, 2);
}

TEST(dma_end_requests_inttc_and_turns_the_vector_off)
{
    power(0);
    ngp_io_write(&m, 0x7C, 0x0B, 0);
    CHECK_EQ(m.dmav[0], 0x2C);
    ngp_dma_end(&m, 0);
    CHECK_EQ(m.dmav[0], 0);
    CHECK(m.ints[NGP_INTTC0].pending);
    ngp_request r[4];
    CHECK_EQ(ngp_pending(&m, r, 4), 1);
    CHECK(r[0].no_dma);
}

TEST(iimc_makes_int0_level_triggered)
{
    power(0);
    ngp_io_write(&m, 0x7B, 0x06, 0);
    CHECK(m.ints[NGP_INT0].level_high);
    ngp_int_set(&m, NGP_INT0, true);
    CHECK(m.ints[NGP_INT0].pending);
    ngp_ack(&m, 0x28);
    CHECK(m.ints[NGP_INT0].pending);
    ngp_int_set(&m, NGP_INT0, false);
    ngp_ack(&m, 0x28);
    CHECK(!m.ints[NGP_INT0].pending);
}

TEST(adc_reads_a_full_battery)
{
    power(0);
    ngp_io_write(&m, 0x70, 0x30, 0);
    ngp_io_write(&m, 0x6D, 0x04, 0);
    CHECK(m.adc.busy);
    ngp_catch_up(&m, 159);
    CHECK(!m.adc.end);
    ngp_catch_up(&m, 160);
    CHECK(m.adc.end);
    CHECK(m.ints[NGP_INTAD].pending);
    CHECK_EQ(ngp_io_read(&m, 0x6D, 160) & 0xC0, 0x80);
    CHECK_EQ(ngp_io_read(&m, 0x60, 160), 0xFF);
    CHECK_EQ(ngp_io_read(&m, 0x61, 160), 0xFF);
    CHECK(!m.ints[NGP_INTAD].pending);
}

TEST(rtc_counts_bcd_and_rolls_over_the_year)
{
    power(0);
    CHECK_EQ(ngp_io_read(&m, 0x96, 0), 0x58);
    ngp_catch_up(&m, NGP_HZ);
    CHECK_EQ(ngp_io_read(&m, 0x96, NGP_HZ), 0x59);
    ngp_io_write(&m, 0x92, 0x12, NGP_HZ);
    ngp_io_write(&m, 0x93, 0x31, NGP_HZ);
    ngp_catch_up(&m, 2ull * NGP_HZ);
    CHECK_EQ(m.rtc.second, 0x00);
    CHECK_EQ(m.rtc.minute, 0x00);
    CHECK_EQ(m.rtc.hour, 0x00);
    CHECK_EQ(m.rtc.day, 0x01);
    CHECK_EQ(m.rtc.month, 0x01);
    CHECK_EQ(m.rtc.year, 0x27);
    CHECK_EQ(m.rtc.weekday, 5);
    CHECK_EQ(ngp_io_read(&m, 0x97, 2ull * NGP_HZ), 0x35);
}

TEST(rtc_february_has_29_days_in_leap_years)
{
    power(0);
    m.rtc = (ngp_rtc){.enable = true, .year = 0x28, .month = 0x02, .day = 0x28, .hour = 0x23, .minute = 0x59, .second = 0x59};
    ngp_catch_up(&m, NGP_HZ);
    CHECK_EQ(m.rtc.day, 0x29);
    m.rtc.year = 0x27;
    m.rtc.day = 0x28;
    m.rtc.hour = 0x23;
    m.rtc.minute = 0x59;
    m.rtc.second = 0x59;
    ngp_catch_up(&m, 2ull * NGP_HZ);
    CHECK_EQ(m.rtc.month, 0x03);
    CHECK_EQ(m.rtc.day, 0x01);
}

TEST(watchdog_expires_unless_cleared)
{
    power(0);
    ngp_io_write(&m, 0x6E, 0x80, 0);
    ngp_catch_up(&m, NGP_HZ - 1);
    ngp_io_write(&m, 0x6F, 0x4E, NGP_HZ - 1);
    ngp_catch_up(&m, 2ull * NGP_HZ - 2);
    CHECK(!m.ints[NGP_INTWD].pending);
    ngp_catch_up(&m, 2ull * NGP_HZ - 1);
    CHECK(m.ints[NGP_INTWD].pending);
    CHECK_EQ(m.watchdog.expired, 1);
    CHECK_EQ(pending_vector(0x24), 8);
    ngp_request r[8];
    unsigned n = ngp_pending(&m, r, 8);
    CHECK(n >= 1);
    CHECK_EQ(r[n - 1].vector, 0x24);
    CHECK(r[n - 1].nmi);
    ngp_io_write(&m, 0x6F, 0xB1, 2ull * NGP_HZ);
    CHECK(!m.watchdog.enable);
}

TEST(joypad_reads_buttons_with_direction_latches)
{
    power(0);
    ngp_set_buttons(&m, NGP_BUTTON_A | NGP_BUTTON_LEFT);
    CHECK_EQ(ngp_io_read(&m, 0xB0, 0), 0x14);
    ngp_set_buttons(&m, NGP_BUTTON_LEFT | NGP_BUTTON_RIGHT | NGP_BUTTON_OPTION);
    CHECK_EQ(ngp_io_read(&m, 0xB0, 0), 0x48);
    CHECK_EQ(ngp_io_read(&m, 0xB1, 0) & 1, 1);
    ngp_set_buttons(&m, NGP_BUTTON_POWER);
    CHECK_EQ(ngp_io_read(&m, 0xB1, 0) & 1, 0);
}

TEST(clock_gear_register)
{
    power(0);
    CHECK_EQ(ngp_io_read(&m, 0x80, 0), 4);
    ngp_io_write(&m, 0x80, 0x02, 0);
    CHECK_EQ(m.gear, 2);
}

TEST(sound_ports_reach_the_t6w28)
{
    power(0);
    ngp_io_write(&m, 0xB8, 0x55, 0);
    CHECK(m.psg.s.psg);
    ngp_io_write(&m, 0xA1, 0x90, 0);
    CHECK_EQ(m.psg.s.tone[0].volume_left, 0);
    ngp_z80_write(&m, 0x4000, 0x9F, 0);
    CHECK_EQ(m.psg.s.tone[0].volume_right, 15);
    ngp_io_write(&m, 0xB8, 0xAA, 64);
    ngp_io_write(&m, 0xA3, 0x80, 64);
    CHECK_EQ(m.psg.s.dac_left, 0x80);
}

static struct {
    int resets, nmis, irqs;
    bool level;
    uint64_t ran_to;
} z;

static void z_run(void *user, uint64_t until)
{
    (void)user;
    z.ran_to = until;
}

static void z_reset(void *user, uint64_t now)
{
    (void)user;
    (void)now;
    z.resets++;
}

static void z_nmi(void *user, uint64_t now)
{
    (void)now;
    ngp *mm = user;
    z.nmis++;
    uint8_t cmd8 = ngp_z80_read(mm, 0x8000, now);
    ngp_z80_write(mm, 0x0010, (uint8_t)(cmd8 + 1u), now);
    ngp_z80_write(mm, 0x8000, (uint8_t)(cmd8 ^ 0xFFu), now);
    ngp_z80_write(mm, 0xC000, 0, now);
}

static void z_irq(void *user, bool level, uint64_t now)
{
    (void)user;
    (void)now;
    z.irqs++;
    z.level = level;
}

TEST(z80_comm_handshake)
{
    power(0);
    memset(&z, 0, sizeof z);
    m.z80 = (ngp_z80_driver){.user = &m, .run = z_run, .reset = z_reset, .nmi = z_nmi, .irq = z_irq};
    ngp_io_write(&m, 0xBA, 0, 10);
    CHECK_EQ(z.nmis, 0);
    ngp_io_write(&m, 0xB9, 0x55, 10);
    CHECK(m.z80_on);
    CHECK_EQ(z.resets, 1);
    ngp_io_write(&m, 0x71, 0x50, 10);
    ngp_io_write(&m, 0xBC, 0x42, 20);
    ngp_io_write(&m, 0xBA, 0, 20);
    CHECK_EQ(z.nmis, 1);
    CHECK_EQ(mem[0x7010], 0x43);
    CHECK_EQ(ngp_io_read(&m, 0xBC, 30), 0xBD);
    CHECK(m.ints[NGP_INT5].pending);
    CHECK_EQ(pending_vector(0x30), 6);
    ngp_ack(&m, 0x30);
    CHECK(!m.ints[NGP_INT5].pending);
    ngp_z80_out(&m, 0xFF, 0, 40);
    ngp_catch_up(&m, 1000);
    CHECK_EQ(z.ran_to, 1000);
    CHECK(ngp_next_event(&m) <= 1000 + 515);
    ngp_io_write(&m, 0xB9, 0xAA, 1000);
    CHECK(!m.z80_on);
}

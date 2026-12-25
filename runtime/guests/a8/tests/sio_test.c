/**
 * @file sio_test.c
 * @brief The SIO bus through the machine: command frames shifted out of
 * POKEY while the PIA holds the command line low, the drive's ACK,
 * Complete and data frame arriving as POKEY serial input IRQs at the
 * manual's byte timing, sector writes, NAKs, ignored frames, the Percom
 * block, and cassette records played while the motor line is low.
 */
#include "machine.h"
#include "runner.h"

#include <string.h>

static rl_a8_machine m;
static uint8_t disk[720 * 128];
static uint8_t dd[384 + 717 * 256];
static uint8_t got[512];
static uint64_t when[512];
static size_t n_got;

static void boot(void)
{
    rl_a8_config cfg = { RL_A8_800XL, RL_ATARI_NTSC, 0, false, false, NULL, 0, NULL, NULL, NULL, NULL };
    CHECK(rl_a8_power_on(&m, &cfg));
    for (size_t i = 0; i < sizeof disk; i++)
        disk[i] = (uint8_t)((i / 128u) * 7u + i);
    rl_a8_write(&m, 0xD208, 0x28, 10);
    rl_a8_write(&m, 0xD204, 0x28, 11);
    rl_a8_write(&m, 0xD206, 0x00, 12);
    rl_a8_write(&m, 0xD20F, 0x23, 13);
    rl_a8_write(&m, 0xD20E, 0x20, 14);
    rl_a8_write(&m, 0xD302, 0x3C, 15);
    rl_a8_write(&m, 0xD303, 0x3C, 16);
}

static uint64_t send_frame(uint64_t t, const uint8_t *bytes, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        rl_a8_write(&m, 0xD20D, bytes[i], t);
        t += 1000;
    }
    return t;
}

static uint64_t command(uint64_t t, uint8_t dev, uint8_t cmd, uint16_t aux)
{
    uint8_t f[5] = { dev, cmd, (uint8_t)aux, (uint8_t)(aux >> 8), 0 };
    f[4] = rl_a8_sio_checksum(f, 4);
    rl_a8_write(&m, 0xD303, 0x34, t);
    t = send_frame(t + 100, f, 5);
    t += 1500;
    rl_a8_write(&m, 0xD303, 0x3C, t);
    return t;
}

static void collect(uint64_t from, uint64_t until)
{
    n_got = 0;
    for (uint64_t c = from; c < until; c++) {
        if (!rl_a8_irq(&m, c))
            continue;
        if (n_got < sizeof got) {
            got[n_got] = rl_a8_read(&m, 0xD20D, c);
            when[n_got] = c;
            n_got++;
        }
        rl_a8_write(&m, 0xD20E, 0x00, c);
        rl_a8_write(&m, 0xD20E, 0x20, c);
    }
}

TEST(sio_checksum_wraps_the_carry)
{
    uint8_t a[3] = { 0xFF, 0x02, 0x01 };
    CHECK_EQ(rl_a8_sio_checksum(a, 3), 0x03);
    uint8_t b[2] = { 0x80, 0x80 };
    CHECK_EQ(rl_a8_sio_checksum(b, 2), 0x01);
}

TEST(sio_read_sector_returns_ack_complete_and_the_frame_on_time)
{
    boot();
    CHECK(rl_a8_sio_mount(&m.sio, 1, disk, sizeof disk, 128, false));
    uint64_t up = command(1000, 0x31, 0x52, 5);
    collect(up, up + 200000);
    CHECK_EQ(n_got, 2u + 128u + 1u);
    CHECK_EQ(got[0], RL_A8_SIO_ACK);
    CHECK_EQ(got[1], RL_A8_SIO_COMPLETE);
    CHECK(memcmp(got + 2, disk + 4 * 128, 128) == 0);
    CHECK_EQ(got[130], rl_a8_sio_checksum(disk + 4 * 128, 128));
    uint64_t us400 = rl_a8_sio_us(&m.sio, 400), us510 = rl_a8_sio_us(&m.sio, 510);
    uint64_t us250 = rl_a8_sio_us(&m.sio, 250), us549 = rl_a8_sio_us(&m.sio, 549);
    uint64_t ack_start = up + us400;
    CHECK_EQ(when[0], ack_start + us510);
    uint64_t c_start = ack_start + us510 + us250;
    CHECK_EQ(when[1], c_start + us510);
    CHECK_EQ(when[2], c_start + us549 + us510);
    CHECK_EQ(when[3] - when[2], us549);
    CHECK_EQ(when[130] - when[2], 128u * us549);
}

TEST(sio_put_sector_writes_the_image_and_completes)
{
    boot();
    CHECK(rl_a8_sio_mount(&m.sio, 2, disk, sizeof disk, 128, false));
    uint64_t up = command(1000, 0x32, 0x50, 720);
    collect(up, up + 3000);
    CHECK_EQ(n_got, 1u);
    CHECK_EQ(got[0], RL_A8_SIO_ACK);
    uint8_t data[129];
    for (unsigned i = 0; i < 128; i++)
        data[i] = (uint8_t)(0xF0u ^ i);
    data[128] = rl_a8_sio_checksum(data, 128);
    uint64_t t = send_frame(up + 3000, data, 129);
    collect(t - 1000, t + 20000);
    CHECK_EQ(n_got, 2u);
    CHECK_EQ(got[0], RL_A8_SIO_ACK);
    CHECK_EQ(got[1], RL_A8_SIO_COMPLETE);
    CHECK(memcmp(disk + 719 * 128, data, 128) == 0);
}

TEST(sio_write_protected_disk_errors_and_keeps_the_sector)
{
    boot();
    CHECK(rl_a8_sio_mount(&m.sio, 1, disk, sizeof disk, 128, true));
    uint8_t before = disk[0];
    uint64_t up = command(1000, 0x31, 0x57, 1);
    collect(up, up + 3000);
    uint8_t data[129];
    memset(data, 0x11, 128);
    data[128] = rl_a8_sio_checksum(data, 128);
    uint64_t t = send_frame(up + 3000, data, 129);
    collect(t - 1000, t + 20000);
    CHECK_EQ(n_got, 2u);
    CHECK_EQ(got[1], RL_A8_SIO_ERROR);
    CHECK_EQ(disk[0], before);
    CHECK_EQ(m.sio.disk[0].status[0] & 0x08, 0x08);
}

TEST(sio_bad_sector_naks_and_status_reports_it)
{
    boot();
    CHECK(rl_a8_sio_mount(&m.sio, 1, disk, sizeof disk, 128, false));
    uint64_t up = command(1000, 0x31, 0x52, 0);
    collect(up, up + 5000);
    CHECK_EQ(n_got, 1u);
    CHECK_EQ(got[0], RL_A8_SIO_NAK);
    up = command(up + 5000, 0x31, 0x53, 0);
    collect(up, up + 20000);
    CHECK_EQ(n_got, 2u + 4u + 1u);
    CHECK_EQ(got[2] & 0x01, 0x01);
    CHECK_EQ(got[3], 0xFF);
    CHECK_EQ(got[4], 0xE0);
}

TEST(sio_ignores_absent_drives_and_bad_checksums)
{
    boot();
    CHECK(rl_a8_sio_mount(&m.sio, 1, disk, sizeof disk, 128, false));
    uint64_t up = command(1000, 0x33, 0x53, 0);
    collect(up, up + 20000);
    CHECK_EQ(n_got, 0u);
    uint8_t f[5] = { 0x31, 0x53, 0, 0, 0x00 };
    rl_a8_write(&m, 0xD303, 0x34, up + 20000);
    uint64_t t = send_frame(up + 20100, f, 5) + 1500;
    rl_a8_write(&m, 0xD303, 0x3C, t);
    collect(t, t + 20000);
    CHECK_EQ(n_got, 0u);
}

TEST(sio_double_density_sizes_and_percom_block)
{
    boot();
    CHECK(!rl_a8_sio_mount(&m.sio, 1, dd, sizeof dd - 1, 256, false));
    CHECK(rl_a8_sio_mount(&m.sio, 1, dd, sizeof dd, 256, false));
    CHECK_EQ(m.sio.disk[0].sectors, 720u);
    size_t off, len;
    CHECK(rl_a8_disk_sector(&m.sio.disk[0], 3, &off, &len));
    CHECK_EQ(off, 256u);
    CHECK_EQ(len, 128u);
    CHECK(rl_a8_disk_sector(&m.sio.disk[0], 4, &off, &len));
    CHECK_EQ(off, 384u);
    CHECK_EQ(len, 256u);
    uint64_t up = command(1000, 0x31, 0x4E, 0);
    collect(up, up + 30000);
    CHECK_EQ(n_got, 2u + 12u + 1u);
    CHECK_EQ(got[2], 40);
    CHECK_EQ(got[5], 18);
    CHECK_EQ(got[7], 4);
    CHECK_EQ(got[8], 0x01);
    CHECK_EQ(got[9], 0x00);
    up = command(up + 30000, 0x31, 0x52, 4);
    collect(up, up + 300000);
    CHECK_EQ(n_got, 2u + 256u + 1u);
}

TEST(sio_cassette_plays_records_while_the_motor_runs)
{
    boot();
    static const uint8_t bytes[] = { 0x55, 0x55, 0xFC, 0xAA };
    static const rl_a8_tape_record recs[] = { { 100, 600, 0, 3 }, { 20, 600, 3, 1 } };
    rl_a8_sio_tape_load(&m.sio, bytes, recs, 2);
    collect(1000, 200000);
    CHECK_EQ(n_got, 0u);
    uint64_t on = 200000;
    rl_a8_write(&m, 0xD302, 0x34, on);
    uint64_t bt = 10u * m.sio.clock_num / (m.sio.clock_den * 600u);
    uint64_t first = on + rl_a8_sio_us(&m.sio, 100000) + bt;
    collect(on, first + 10);
    CHECK_EQ(n_got, 1u);
    CHECK_EQ(when[0], first);
    CHECK_EQ(got[0], 0x55);
    rl_a8_write(&m, 0xD302, 0x3C, first + 10);
    collect(first + 10, first + 60000);
    CHECK_EQ(n_got, 0u);
    rl_a8_write(&m, 0xD302, 0x34, first + 50010);
    collect(first + 60000, first + 50000 + 3 * bt + rl_a8_sio_us(&m.sio, 20000) + 10);
    CHECK_EQ(n_got, 3u);
    CHECK_EQ(when[0], first + bt + 50000);
    CHECK_EQ(got[1], 0xFC);
    CHECK_EQ(when[2], first + 50000 + 3 * bt + rl_a8_sio_us(&m.sio, 20000));
    CHECK_EQ(got[2], 0xAA);
}

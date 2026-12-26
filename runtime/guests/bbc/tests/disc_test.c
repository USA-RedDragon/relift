/**
 * @file disc_test.c
 * @brief The 1770 on the B+ and the Master through the machine's SHEILA
 * addresses with a synthetic disc: an RLFLOPPY image built here (FM, two
 * sectors of 256 bytes per track, our own pattern bytes) is loaded with
 * rl_floppy_image_load and inserted in the drives; restore, seek and read
 * sector are issued through the latch and the register window, the data
 * moves one byte per NMI, and the status bits and the INTRQ NMI at the end
 * are checked.
 */
#include "machine.h"
#include "runner.h"
#include "fixture_bytes.h"

#include <stdlib.h>
#include <string.h>

#define CYLS 5u
#define HEADS 2u
#define SECS 2u
#define SECLEN 256u
#define NS_PER_CYCLE 500u

static rl_bbc_machine m;
static uint8_t os[RL_BBC_OS_SIZE];
static rl_floppy_image img[2];
static uint8_t file[2][16384];
static uint64_t now;

static uint8_t pat(unsigned disc, unsigned c, unsigned h, unsigned r, unsigned i)
{
    return (uint8_t)(disc * 17u + c * 37u + h * 91u + r * 53u + i);
}

static void put16(uint8_t *p, unsigned v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v)
{
    put16(p, v & 0xFFFFu);
    put16(p + 2, v >> 16);
}

static size_t build(unsigned disc, uint8_t *f)
{
    memset(f, 0, 16384);
    memcpy(f, "RLFLOPPY", 8);
    put32(f + 8, 1);
    put16(f + 12, CYLS);
    f[14] = HEADS;
    f[15] = 1;
    put32(f + 16, 0);
    put32(f + 20, 32);
    put16(f + 24, 300);
    size_t secs_at = 32u + CYLS * HEADS * 32u;
    size_t data_at = secs_at + CYLS * HEADS * SECS * 28u;
    for (unsigned c = 0; c < CYLS; c++) {
        for (unsigned h = 0; h < HEADS; h++) {
            unsigned t = c * HEADS + h;
            uint8_t *e = f + 32 + t * 32u;
            e[0] = 2;
            e[1] = 0;
            put16(e + 2, SECS);
            put32(e + 4, 4000);
            put32(e + 8, (uint32_t)(secs_at + t * SECS * 28u));
            e[24] = 40;
            e[25] = 26;
            e[26] = 11;
            e[27] = 27;
            e[28] = 0xFF;
            for (unsigned r = 0; r < SECS; r++) {
                uint8_t *s = f + secs_at + (t * SECS + r) * 28u;
                s[0] = (uint8_t)c;
                s[1] = (uint8_t)h;
                s[2] = (uint8_t)r;
                s[3] = 1;
                s[5] = 1;
                put32(s + 8, 0xFFFFFFFFu);
                put32(s + 12, SECLEN);
                put32(s + 16, (uint32_t)data_at);
                for (unsigned i = 0; i < SECLEN; i++)
                    f[data_at + i] = pat(disc, c, h, r, i);
                data_at += SECLEN;
            }
        }
    }
    return data_at;
}

static void boot(rl_bbc_model model)
{
    memset(os, 0xEA, sizeof os);
    rl_bbc_config cfg = {model, os, sizeof os, NULL};
    CHECK(rl_bbc_power_on(&m, &cfg));
    now = 0;
    for (unsigned d = 0; d < 2; d++) {
        size_t n = build(d, file[d]);
        memset(&img[d], 0, sizeof img[d]);
        CHECK(rl_floppy_image_load(&img[d], file[d], n));
        rl_bbc_insert_disc(&m, d, &img[d], 0);
    }
}

static void unboot(void)
{
    rl_bbc_power_off(&m);
    for (unsigned d = 0; d < 2; d++)
        rl_floppy_image_free(&img[d]);
}

static uint16_t latch_addr(rl_bbc_model model) { return model == RL_BBC_MASTER ? 0xFE24 : 0xFE80; }
static uint16_t reg_addr(rl_bbc_model model, unsigned reg) { return (uint16_t)((model == RL_BBC_MASTER ? 0xFE28 : 0xFE84) + reg); }

static uint8_t latch_value(rl_bbc_model model, unsigned unit, unsigned side)
{
    if (model == RL_BBC_MASTER)
        return (uint8_t)((1u << unit) | 0x04u | (side << 4) | 0x20u);
    return (uint8_t)((1u << unit) | (side << 2) | 0x08u | 0x20u);
}

static uint8_t rd(uint16_t a)
{
    uint8_t v = rl_bbc_read(&m, a, now);
    now += 4;
    return v;
}

static void wr(uint16_t a, uint8_t v)
{
    rl_bbc_write(&m, a, v, now);
    now += 4;
}

static bool wait_nmi(uint64_t limit_cycles)
{
    uint64_t end = now + limit_cycles;
    while (now < end) {
        if (rl_bbc_take_nmi(&m))
            return true;
        uint64_t next = rl_bbc_next_event(&m, now);
        if (next == RL_BBC_NEVER || next > end)
            next = end;
        if (next <= now)
            next = now + 1;
        now = next;
        rl_bbc_run_to(&m, now);
    }
    return rl_bbc_take_nmi(&m);
}

static void command(rl_bbc_model model, uint8_t cmd)
{
    rd(reg_addr(model, 0));
    wr(reg_addr(model, 0), cmd);
}

static void restore(rl_bbc_model model)
{
    command(model, 0x03);
    CHECK(wait_nmi(40000000));
    uint8_t st = rd(reg_addr(model, 0));
    CHECK_EQ(st & 0x01, 0);
    CHECK_EQ(st & 0x04, 0x04);
    CHECK_EQ(rd(reg_addr(model, 1)), 0);
}

static void seek(rl_bbc_model model, unsigned track)
{
    wr(reg_addr(model, 3), (uint8_t)track);
    command(model, 0x13);
    CHECK(wait_nmi(40000000));
    CHECK_EQ(rd(reg_addr(model, 0)) & 0x19, 0);
    CHECK_EQ(rd(reg_addr(model, 1)), track);
}

static unsigned read_sector(rl_bbc_model model, unsigned sector, uint8_t *out, unsigned *nmis)
{
    wr(reg_addr(model, 2), (uint8_t)sector);
    command(model, 0x80);
    unsigned n = 0;
    *nmis = 0;
    while (n < SECLEN + 8u) {
        if (!wait_nmi(4000000))
            break;
        (*nmis)++;
        uint8_t st = rd(reg_addr(model, 0));
        if (st & 0x02) {
            uint8_t b = rd(reg_addr(model, 3));
            if (n < SECLEN)
                out[n] = b;
            n++;
        } else {
            break;
        }
    }
    return n;
}

static void run_model(rl_bbc_model model, unsigned unit, unsigned side, unsigned track, unsigned sector)
{
    boot(model);
    wr(latch_addr(model), latch_value(model, unit, side));
    CHECK_EQ(m.fdc_latch, latch_value(model, unit, side));
    restore(model);
    seek(model, track);
    CHECK_EQ(rl_floppy_cylinder(&m.drive[unit]), track);
    uint8_t got[SECLEN];
    unsigned nmis;
    unsigned n = read_sector(model, sector, got, &nmis);
    CHECK_EQ(n, SECLEN);
    for (unsigned i = 0; i < SECLEN; i++)
        CHECK_EQ(got[i], pat(unit, track, side, sector, i));
    CHECK_EQ(nmis, SECLEN + 1u);
    uint8_t st = rd(reg_addr(model, 0));
    CHECK_EQ(st & 0x9F, 0x80);
    CHECK_EQ(rd(reg_addr(model, 2)), sector);
    CHECK(!m.fdc_drq);
    CHECK(!m.nmi_level);
    unboot();
}

TEST(bplus_1770_restore_seek_and_read_sector_move_the_bytes_by_nmi)
{
    run_model(RL_BBC_BPLUS, 0, 0, 2, 1);
}

TEST(bplus_1770_reads_the_second_side_of_the_second_drive)
{
    run_model(RL_BBC_BPLUS, 1, 1, 3, 0);
}

TEST(master_1770_restore_seek_and_read_sector_move_the_bytes_by_nmi)
{
    run_model(RL_BBC_MASTER, 0, 0, 4, 0);
}

TEST(master_1770_reads_the_second_side_of_the_second_drive)
{
    run_model(RL_BBC_MASTER, 1, 1, 1, 1);
}

TEST(read_sector_of_a_missing_sector_ends_in_record_not_found)
{
    boot(RL_BBC_BPLUS);
    wr(latch_addr(RL_BBC_BPLUS), latch_value(RL_BBC_BPLUS, 0, 0));
    restore(RL_BBC_BPLUS);
    uint8_t got[SECLEN];
    unsigned nmis;
    unsigned n = read_sector(RL_BBC_BPLUS, 9, got, &nmis);
    CHECK_EQ(n, 0);
    CHECK_EQ(rd(reg_addr(RL_BBC_BPLUS, 0)) & 0x10, 0x10);
    unboot();
}

TEST(read_sector_with_no_drive_selected_stays_busy_and_raises_no_drq)
{
    boot(RL_BBC_BPLUS);
    wr(latch_addr(RL_BBC_BPLUS), 0x20);
    command(RL_BBC_BPLUS, 0x80);
    now += 4000000;
    rl_bbc_run_to(&m, now);
    CHECK(!m.fdc_drq);
    CHECK_EQ(rd(reg_addr(RL_BBC_BPLUS, 0)) & 0x03, 0x01);
    unboot();
}

TEST(clearing_the_run_bit_resets_the_controller_and_drops_its_lines)
{
    boot(RL_BBC_BPLUS);
    wr(latch_addr(RL_BBC_BPLUS), latch_value(RL_BBC_BPLUS, 0, 0));
    command(RL_BBC_BPLUS, 0x03);
    wr(latch_addr(RL_BBC_BPLUS), (uint8_t)(latch_value(RL_BBC_BPLUS, 0, 0) & ~0x20u));
    now += 400;
    rl_bbc_run_to(&m, now);
    CHECK_EQ(rd(reg_addr(RL_BBC_BPLUS, 0)) & 0x01, 0);
    CHECK(!m.fdc_drq);
    unboot();
}

TEST(converted_ssd_catalogue_sector_reads_through_the_full_path)
{
    memset(os, 0xEA, sizeof os);
    rl_bbc_config cfg = {RL_BBC_BPLUS, os, sizeof os, NULL};
    CHECK(rl_bbc_power_on(&m, &cfg));
    now = 0;
    memset(&img[0], 0, sizeof img[0]);
    CHECK(rl_floppy_image_load(&img[0], bbc_disc, sizeof bbc_disc));
    CHECK_EQ(img[0].cylinders, 2u);
    CHECK_EQ(img[0].heads, 1u);
    rl_bbc_insert_disc(&m, 0, &img[0], 0);
    wr(latch_addr(RL_BBC_BPLUS), latch_value(RL_BBC_BPLUS, 0, 0));
    restore(RL_BBC_BPLUS);
    uint8_t got[SECLEN];
    unsigned nmis;
    CHECK_EQ(read_sector(RL_BBC_BPLUS, 0, got, &nmis), SECLEN);
    CHECK(!memcmp(got, "SYNTHETI", 8));
    CHECK_EQ(read_sector(RL_BBC_BPLUS, 1, got, &nmis), SECLEN);
    CHECK_EQ(got[4], 0x01);
    CHECK_EQ(got[6], 0x20);
    seek(RL_BBC_BPLUS, 1);
    CHECK_EQ(read_sector(RL_BBC_BPLUS, 2, got, &nmis), SECLEN);
    CHECK_EQ(got[0], 3);
    rl_bbc_power_off(&m);
    rl_floppy_image_free(&img[0]);
}

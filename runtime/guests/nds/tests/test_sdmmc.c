/**
 * @file test_sdmmc.c
 * @brief The DSi's SD/MMC host with the SD card and the eMMC behind the one storage interface: the SD and MMC init
 * sequences with their responses, single and multiple block reads and writes through FIFO16 and FIFO32, SDHC block
 * addresses, NDMA start mode 08h, a small FAT image built here and a host folder shown as a FAT volume with its
 * write-back, the decrypted NAND check, the AES key slot 3 pass-through for eMMC data and the stops for every other
 * AES use, the SCFG_EXT7 gates and the DS mode.
 */
#include "ndst.h"

#include "nds_int.h"

#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#define SD(o) (0x04004800u + (o))
#define AES_CNT 0x04004400u
#define AES_BLKCNT 0x04004404u
#define AES_WRFIFO 0x04004408u
#define AES_RDFIFO 0x0400440Cu
#define AES_KEY3 0x040044D0u
#define IF2 0x0400021Cu
#define NDMA7(r) (0x04004104u + 4u * (r))

enum { RESPEND = 1, DATAEND = 4, CMDTIMEOUT = 1u << 22, RXRDY = 1u << 24, TXRQ = 1u << 25, ACMD = 0x40 };

typedef struct ramdev {
    rl_nds_blockdev b;
    uint8_t *data;
    unsigned flush_calls, write_calls;
    bool fail_flush, fail_read, fail_write;
} ramdev;

static int ram_read(rl_nds_blockdev *d, uint64_t lba, uint32_t count, uint8_t *out)
{
    ramdev *r = (ramdev *)d;
    if (r->fail_read)
        return -1;
    for (uint32_t i = 0; i < count; i++) {
        uint8_t *o = out + (size_t)i * 512;
        if (lba + i >= d->sectors)
            memset(o, 0, 512);
        else if (r->data)
            memcpy(o, r->data + (lba + i) * 512, 512);
        else
            for (unsigned k = 0; k < 512; k++)
                o[k] = (uint8_t)((lba + i) * 7 + k);
    }
    return 0;
}

static int ram_write(rl_nds_blockdev *d, uint64_t lba, uint32_t count, const uint8_t *in)
{
    ramdev *r = (ramdev *)d;
    if (r->fail_write || !r->data || lba + count > d->sectors)
        return -1;
    r->write_calls++;
    memcpy(r->data + lba * 512, in, (size_t)count * 512);
    return 0;
}

static int ram_flush(rl_nds_blockdev *d)
{
    ramdev *r = (ramdev *)d;
    r->flush_calls++;
    return r->fail_flush ? -1 : 0;
}

static void ram_close(rl_nds_blockdev *d)
{
    free(((ramdev *)d)->data);
    free(d);
}

static ramdev *ram(uint64_t sectors, bool backed)
{
    ramdev *r = calloc(1, sizeof *r);
    r->b = (rl_nds_blockdev){.sectors = sectors, .read = ram_read, .write = ram_write, .flush = ram_flush, .close = ram_close};
    if (backed)
        r->data = calloc(sectors, 512);
    return r;
}

static void put16(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v)
{
    put16(p, v);
    put16(p + 2, v >> 16);
}

static uint32_t get16(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }
static uint32_t get32(const uint8_t *p) { return get16(p) | get16(p + 2) << 16; }

static const char hello[] = "Hello, relift";

/**
 * @brief A 4 MiB disk with an MBR and one FAT12 partition at sector 64 (4-sector clusters, two 6-sector FATs, 512 root
 * entries) holding HELLO.TXT in cluster 2. A second partition entry is added when two is set.
 */
static ramdev *fat_image(bool two)
{
    ramdev *r = ram(8192, true);
    uint8_t *d = r->data;
    uint8_t *e = d + 0x1BE;
    e[4] = 0x01;
    put32(e + 8, 64);
    put32(e + 12, two ? 4000 : 8128);
    if (two) {
        e[16 + 4] = 0x01;
        put32(e + 16 + 8, 4064);
        put32(e + 16 + 12, 4128);
    }
    d[0x1FE] = 0x55;
    d[0x1FF] = 0xAA;
    uint8_t *v = d + 64 * 512;
    memcpy(v, "\xEB\x3C\x90TESTFAT ", 11);
    put16(v + 0x0B, 512);
    v[0x0D] = 4;
    put16(v + 0x0E, 1);
    v[0x10] = 2;
    put16(v + 0x11, 512);
    put16(v + 0x13, two ? 4000 : 8128);
    v[0x15] = 0xF8;
    put16(v + 0x16, 6);
    put32(v + 0x1C, 64);
    v[0x26] = 0x29;
    v[0x1FE] = 0x55;
    v[0x1FF] = 0xAA;
    for (unsigned f = 0; f < 2; f++) {
        uint8_t *fat = d + (65 + 6 * f) * 512;
        fat[0] = 0xF8;
        fat[1] = 0xFF;
        fat[2] = 0xFF;
        fat[3] = 0xFF;
        fat[4] = 0x0F;
    }
    uint8_t *root = d + 77 * 512;
    memcpy(root, "HELLO   TXT", 11);
    root[11] = 0x20;
    put16(root + 26, 2);
    put32(root + 28, sizeof hello - 1);
    memcpy(d + 109 * 512, hello, sizeof hello - 1);
    return r;
}

static ndst *machine(bool dsi)
{
    ndst *t = ndst_new();
    if (dsi)
        rl_nds_set_dsi(t->m, true);
    ndst_to(t, RL_NDS_ARM9, 1ull << 40);
    return t;
}

static void advance(ndst *t, uint64_t ticks) { ndst_to(t, RL_NDS_ARM7, rl_sched_now(t->k[RL_NDS_ARM7]) + ticks); }

static uint32_t status(ndst *t) { return r7(t, SD(0x1C), 4); }

static void ack(ndst *t, uint32_t bits) { w7(t, SD(0x1C), 4, ~bits); }

/** @brief Sends command idx (with ACMD in the type bits for an ACMD) and lets it finish; returns IRQ_STATUS. */
static uint32_t cmd(ndst *t, unsigned idx, uint32_t arg)
{
    ack(t, 0xFFFFFFFFu);
    w7(t, SD(0x04), 4, arg);
    w7(t, SD(0x00), 2, idx);
    advance(t, 20000);
    return status(t);
}

static uint32_t resp(ndst *t, unsigned word) { return r7(t, SD(0x0C) + 4 * word, 4); }

/** @brief Port port (0 SD, 1 eMMC) selected, the clock on at HCLK/2, 512-byte blocks. */
static void host(ndst *t, unsigned port)
{
    w7(t, SD(0x02), 2, 0x400u | port);
    w7(t, SD(0x24), 2, 0x100);
    w7(t, SD(0x26), 2, 0x200);
}

/** @brief The SD init sequence to the transfer state; returns the OCR. */
static uint32_t sd_init(ndst *t)
{
    host(t, 0);
    cmd(t, 0, 0);
    cmd(t, 8, 0x1AA);
    cmd(t, 55, 0);
    cmd(t, ACMD | 41, 0x40FF8000u);
    uint32_t ocr = resp(t, 0);
    cmd(t, 2, 0);
    cmd(t, 3, 0);
    uint32_t rca = resp(t, 0) >> 16;
    cmd(t, 7, rca << 16);
    return ocr;
}

static void emmc_init(ndst *t)
{
    host(t, 1);
    cmd(t, 0, 0);
    cmd(t, 1, 0x40FF8080u);
    cmd(t, 2, 0);
    cmd(t, 3, 1u << 16);
    cmd(t, 7, 1u << 16);
}

TEST(sd_physical_v2_00_sec_4_10_1_table_4_35_card_status_lifetimes)
{
    enum { CURRENT_STATE_SX_B = 15u << 9, READY_SX_A = 1u << 8, ILLEGAL_ER_B = 1u << 22, ERROR_ERX_C = 1u << 19 };
    ndst *t = machine(true);
    ramdev *disk = ram(8192, false);
    CHECK_EQ(rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_SD, &disk->b), 0);
    sd_init(t);
    const unsigned rca = 1u << 16, standby = 3u << 9, transfer = 4u << 9 | READY_SX_A;
    const unsigned mask = CURRENT_STATE_SX_B | READY_SX_A | ILLEGAL_ER_B | ERROR_ERX_C;
    for (unsigned i = 0; i < 2; ++i) {
        CHECK_EQ(cmd(t, 0x40D, rca) & RESPEND, RESPEND);
        CHECK_EQ(resp(t, 0) & mask, transfer);
    }
    disk->fail_read = true;
    CHECK_EQ(cmd(t, 17, 0) & (RESPEND | RXRDY), RESPEND);
    CHECK_EQ(resp(t, 0) & mask, transfer);
    cmd(t, 0x507, 0);
    CHECK_EQ(cmd(t, 0x410, 512) & CMDTIMEOUT, CMDTIMEOUT);
    CHECK_EQ(cmd(t, 0x40D, rca) & RESPEND, RESPEND);
    CHECK_EQ(resp(t, 0) & mask, standby | ILLEGAL_ER_B | ERROR_ERX_C);
    CHECK_EQ(cmd(t, 0x40D, rca) & RESPEND, RESPEND);
    CHECK_EQ(resp(t, 0) & mask, standby);
    CHECK_EQ(cmd(t, 0x410, 512) & CMDTIMEOUT, CMDTIMEOUT);
    CHECK_EQ(cmd(t, 0x609, rca) & RESPEND, RESPEND);
    CHECK_EQ(cmd(t, 0x40D, rca) & RESPEND, RESPEND);
    CHECK_EQ(resp(t, 0) & mask, standby);
}

TEST(sdsc_cmd16_limits_reads_to_the_card_block_length)
{
    ndst *t = machine(true);
    ramdev *disk = ram(8192, false);
    CHECK_EQ(rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_SD, &disk->b), 0);
    CHECK_EQ(sd_init(t) & (1u << 30), 0u);
    CHECK_EQ(cmd(t, 16, 4) & RESPEND, RESPEND);
    CHECK_EQ(resp(t, 0) & (1u << 29), 0u);
    CHECK_EQ(cmd(t, 17, 508) & (RESPEND | RXRDY), RESPEND | RXRDY);
    CHECK_EQ(r7(t, SD(0x30), 2), 0xFDFCu);
    CHECK_EQ(r7(t, SD(0x30), 2), 0xFFFEu);
    CHECK_EQ(r7(t, SD(0x30), 2), 0u);
    CHECK_EQ(status(t) & DATAEND, DATAEND);
    CHECK_EQ(cmd(t, 16, 513) & RESPEND, RESPEND);
    CHECK_EQ(resp(t, 0) & (1u << 29), 1u << 29);
    CHECK_EQ(cmd(t, 17, 510) & (RESPEND | RXRDY), RESPEND);
    CHECK_EQ(resp(t, 0) & (1u << 30), 1u << 30);
    w7(t, SD(0x26), 2, 4);
    w7(t, SD(0x08), 2, 0x100);
    w7(t, SD(0x0A), 2, 2);
    CHECK_EQ(cmd(t, 18, 508) & (RESPEND | RXRDY), RESPEND | RXRDY);
    CHECK_EQ(r7(t, SD(0x30), 2), 0xFDFCu);
    CHECK_EQ(r7(t, SD(0x30), 2), 0xFFFEu);
    advance(t, 20000);
    CHECK_EQ(r7(t, SD(0x30), 2), 0x0807u);
    CHECK_EQ(r7(t, SD(0x30), 2), 0x0A09u);
    CHECK_EQ(status(t) & DATAEND, DATAEND);
}

TEST(sdsc_without_partial_writes_rejects_short_cmd24_and_cmd25)
{
    ndst *t = machine(true);
    ramdev *disk = ram(8192, true);
    CHECK_EQ(rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_SD, &disk->b), 0);
    CHECK_EQ(sd_init(t) & (1u << 30), 0u);
    CHECK_EQ(cmd(t, 16, 16) & RESPEND, RESPEND);
    CHECK_EQ(resp(t, 0) & (1u << 29), 0u);
    w7(t, SD(0x26), 2, 16);
    for (unsigned idx = 24; idx <= 25; idx++) {
        CHECK_EQ(cmd(t, idx, 512) & (RESPEND | TXRQ), RESPEND);
        CHECK_EQ(resp(t, 0) & (1u << 29), 1u << 29);
        CHECK_EQ(disk->write_calls, 0u);
    }
    CHECK_EQ(cmd(t, 16, 512) & RESPEND, RESPEND);
    w7(t, SD(0x26), 2, 512);
    CHECK_EQ(cmd(t, 24, 514) & (RESPEND | TXRQ), RESPEND);
    CHECK_EQ(resp(t, 0) & (1u << 30), 1u << 30);
    CHECK_EQ(cmd(t, 24, 512) & (RESPEND | TXRQ), RESPEND | TXRQ);
    for (unsigned i = 0; i < 256; i++)
        w7(t, SD(0x30), 2, 0xBA00u | i);
    advance(t, 20000);
    CHECK_EQ(status(t) & DATAEND, DATAEND);
    CHECK_EQ(disk->write_calls, 1u);
    CHECK_EQ(get16(disk->data + 512), 0xBA00u);
    CHECK_EQ(get16(disk->data + 1022), 0xBAFFu);
    CHECK_EQ(get16(disk->data + 510), 0u);
    CHECK_EQ(get16(disk->data + 1024), 0u);
}

TEST(sd_general_commands_observe_card_state_and_address)
{
    ndst *t = machine(true);
    ramdev *disk = ram(8192, true);
    CHECK_EQ(rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_SD, &disk->b), 0);
    const uint32_t command_end = RESPEND | CMDTIMEOUT;
    const uint32_t state = 15u << 9;
    const uint32_t illegal = 1u << 22;
    host(t, 0);
    CHECK_EQ(cmd(t, 0x300, 0) & command_end, RESPEND);
    CHECK_EQ(cmd(t, 0x408, 0x1A6) & command_end, RESPEND);
    CHECK_EQ(resp(t, 0), 0x1A6u);
    CHECK_EQ(cmd(t, 0x408, 0x2A6) & command_end, CMDTIMEOUT);
    CHECK_EQ(cmd(t, 0x40D, 1u << 16) & command_end, CMDTIMEOUT);
    cmd(t, 55, 0);
    cmd(t, ACMD | 41, 0x40FF8000u);
    CHECK_EQ(cmd(t, 0x602, 0) & command_end, RESPEND);
    uint32_t cid[4];
    for (unsigned i = 0; i < 4; ++i)
        cid[i] = resp(t, i);
    CHECK_EQ(cmd(t, 0x403, 0) & command_end, RESPEND);
    uint32_t rca = resp(t, 0) & 0xFFFF0000u;
    CHECK(rca);
    uint32_t not_rca = rca ^ 0x80000000u;
    CHECK_EQ(cmd(t, 0x609, not_rca) & command_end, CMDTIMEOUT);
    CHECK_EQ(cmd(t, 0x609, rca) & command_end, RESPEND);
    CHECK(resp(t, 0) != cid[0] || resp(t, 1) != cid[1] || resp(t, 2) != cid[2]);
    CHECK_EQ(cmd(t, 0x60A, rca) & command_end, RESPEND);
    for (unsigned i = 0; i < 4; ++i)
        CHECK_EQ(resp(t, i), cid[i]);
    CHECK_EQ(cmd(t, 0x507, not_rca) & command_end, CMDTIMEOUT);
    CHECK_EQ(cmd(t, 0x40D, rca) & command_end, RESPEND);
    CHECK_EQ(resp(t, 0) & state, 3u << 9);
    CHECK_EQ(cmd(t, 0x507, rca) & command_end, RESPEND);
    CHECK_EQ(resp(t, 0) & state, 3u << 9);
    CHECK_EQ(cmd(t, 0x40D, rca) & command_end, RESPEND);
    CHECK_EQ(resp(t, 0) & state, 4u << 9);
    CHECK_EQ(cmd(t, 0x507, rca) & command_end, CMDTIMEOUT);
    CHECK_EQ(cmd(t, 0x609, rca) & command_end, CMDTIMEOUT);
    CHECK_EQ(cmd(t, 0x60A, rca) & command_end, CMDTIMEOUT);
    CHECK_EQ(cmd(t, 0x40D, not_rca) & command_end, CMDTIMEOUT);
    CHECK_EQ(cmd(t, 0x40D, rca) & command_end, RESPEND);
    CHECK_EQ(resp(t, 0) & (state | illegal), (4u << 9) | illegal);
    CHECK_EQ(cmd(t, 0x40D, rca) & command_end, RESPEND);
    CHECK_EQ(resp(t, 0) & (state | illegal), 4u << 9);
    CHECK_EQ(cmd(t, 0x307, 0) & command_end, RESPEND);
    CHECK_EQ(cmd(t, 0x40D, rca) & command_end, RESPEND);
    CHECK_EQ(resp(t, 0) & state, 3u << 9);
    CHECK_EQ(cmd(t, 0x300, 0) & command_end, RESPEND);
    CHECK_EQ(cmd(t, 0x40D, rca) & command_end, CMDTIMEOUT);
    CHECK_EQ(cmd(t, 0x408, 0x15C) & command_end, RESPEND);
    CHECK_EQ(resp(t, 0), 0x15Cu);
}

TEST(mmc_general_commands_preserve_response_kind_and_card_state)
{
    ndst *t = machine(true);
    ramdev *disk = ram(8192, true);
    CHECK_EQ(rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_EMMC, &disk->b), 0);
    const uint32_t rca = 0x19u << 16;
    const uint32_t ends = RESPEND | CMDTIMEOUT;
    const uint32_t state = 15u << 9;
    host(t, 1);
    CHECK_EQ(cmd(t, 0x300, 0) & ends, RESPEND);
    CHECK_EQ(cmd(t, 0x408, 0x1AA) & ends, CMDTIMEOUT);
    CHECK_EQ(cmd(t, 0x701, 0x40000001u) & ends, RESPEND);
    CHECK_EQ(resp(t, 0), 0x00FF8080u);
    CHECK_EQ(cmd(t, 0x701, 0x40FF8080u) & ends, RESPEND);
    CHECK_EQ(cmd(t, 0x602, 0) & ends, RESPEND);
    uint32_t cid[4];
    for (unsigned i = 0; i < 4; ++i)
        cid[i] = resp(t, i);
    CHECK_EQ(cmd(t, 0x403, rca) & ends, RESPEND);
    CHECK_EQ(cmd(t, 0x609, rca) & ends, RESPEND);
    CHECK(resp(t, 0) != cid[0] || resp(t, 1) != cid[1] || resp(t, 2) != cid[2]);
    CHECK_EQ(cmd(t, 0x60A, rca) & ends, RESPEND);
    for (unsigned i = 0; i < 4; ++i)
        CHECK_EQ(resp(t, i), cid[i]);
    CHECK_EQ(cmd(t, 0x40D, rca) & ends, RESPEND);
    CHECK_EQ(resp(t, 0) & state, 3u << 9);
    CHECK_EQ(cmd(t, 0x507, rca) & ends, RESPEND);
    CHECK_EQ(resp(t, 0) & state, 3u << 9);
    CHECK_EQ(cmd(t, 0x507, rca) & ends, CMDTIMEOUT);
    CHECK_EQ(cmd(t, 8, 0) & (ends | RXRDY), RESPEND | RXRDY);
    for (unsigned i = 0; i < 256; ++i)
        (void)r7(t, SD(0x30), 2);
    CHECK_EQ(cmd(t, 0x609, rca) & ends, CMDTIMEOUT);
    CHECK_EQ(cmd(t, 0x60A, rca) & ends, CMDTIMEOUT);
    CHECK_EQ(cmd(t, 0x40D, rca) & ends, RESPEND);
    CHECK_EQ(resp(t, 0) & state, 4u << 9);
    disk->fail_read = true;
    cmd(t, 17, 0);
    CHECK_EQ(cmd(t, 0x40D, rca ^ 0x80000000u) & ends, CMDTIMEOUT);
    CHECK_EQ(cmd(t, 0x40D, rca) & ends, RESPEND);
    CHECK(resp(t, 0) & (1u << 19));
    CHECK_EQ(cmd(t, 0x40D, rca) & ends, RESPEND);
    CHECK_EQ(resp(t, 0) & (1u << 19), 0);
    CHECK_EQ(cmd(t, 0x437, 0) & ends, CMDTIMEOUT);
    CHECK_EQ(cmd(t, 0x307, 0) & ends, RESPEND);
    CHECK_EQ(cmd(t, 0x40D, rca) & ends, RESPEND);
    CHECK_EQ(resp(t, 0) & (state | (1u << 22)), 3u << 9);
}

TEST(sd_cmd_explicit_illegal_data_settings_do_not_reach_the_card)
{
    ndst *t = machine(true);
    rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_SD, &fat_image(false)->b);
    sd_init(t);
    const uint32_t ila = 1u << 31;
    const uint32_t busy = 1u << 30;
    const uint32_t effects = ila | busy | RESPEND | DATAEND | RXRDY | TXRQ | CMDTIMEOUT;
    w7(t, SD(0x20), 4, ~ila);

    const uint16_t invalid[] = {0x0D0Cu, 0x0B00u};
    for (unsigned i = 0; i < sizeof invalid / sizeof invalid[0]; i++) {
        ack(t, UINT32_MAX);
        w7(t, IF2, 4, NDS_IE2_SDMMC);
        const uint32_t before = resp(t, 0);
        w7(t, SD(0), 2, invalid[i]);
        CHECK_EQ(status(t) & effects, ila);
        CHECK(r7(t, IF2, 4) & NDS_IE2_SDMMC);
        advance(t, 20000);
        CHECK_EQ(status(t) & effects, ila);
        CHECK_EQ(resp(t, 0), before);
    }
    CHECK_EQ(cmd(t, 0x040Du, 1u << 16) & effects, RESPEND);
    CHECK_EQ(resp(t, 0) >> 9 & 0xFu, 4);
    CHECK_EQ(cmd(t, 0x080Du, 1u << 16) & effects, RESPEND);
    CHECK_EQ(resp(t, 0) >> 9 & 0xFu, 4);
}

TEST(sd_cmd_no_response_mode_does_not_latch_a_card_reply)
{
    ndst *t = machine(true);
    rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_SD, &fat_image(false)->b);
    host(t, 0);
    CHECK_EQ(cmd(t, 0x0408, 0x1AA) & (RESPEND | CMDTIMEOUT), RESPEND);
    CHECK_EQ(resp(t, 0), 0x1AA);
    CHECK_EQ(cmd(t, 0x0308, 0x155) & (RESPEND | CMDTIMEOUT), RESPEND);
    CHECK_EQ(resp(t, 0), 0x1AA);
    CHECK_EQ(resp(t, 1), 0);
}

TEST(sd_cmd_expecting_a_response_times_out_on_silent_card_command)
{
    ndst *t = machine(true);
    rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_SD, &fat_image(false)->b);
    host(t, 0);
    CHECK_EQ(cmd(t, 0x0408, 0x1AA) & (RESPEND | CMDTIMEOUT), RESPEND);
    CHECK_EQ(cmd(t, 0x0400, 0) & (RESPEND | CMDTIMEOUT), CMDTIMEOUT);
    CHECK_EQ(r7(t, SD(0x2C), 4) & 0x10000, 0x10000);
    CHECK_EQ(resp(t, 0), 0x1AA);
    CHECK_EQ(cmd(t, 0x0300, 0) & (RESPEND | CMDTIMEOUT), RESPEND);
    CHECK_EQ(resp(t, 0), 0x1AA);
}

TEST(sd_cmd_explicit_modes_preserve_or_replace_seeded_response_history)
{
    static const struct {
        uint8_t rep, index;
        uint32_t arg, reply[4];
        const char *stop;
    } cases[] = {
        {4, 8, 0x155, {0x155}, NULL},
        {5, 12, 0, {0x900}, NULL},
        {6, 2, 0, {0x000101AC, 0x31100000, 0x524C5344, 0x0000524C}, NULL},
        {7, ACMD | 41, 0x40FF8000u, {0x80FF8000u}, NULL},
        {1, 8, 0x155, {0}, "DSi SD/MMC: unsupported SD_CMD response encoding 1"},
        {2, 8, 0x155, {0}, "DSi SD/MMC: unsupported SD_CMD response encoding 2"},
    };
    const uint32_t events = RESPEND | CMDTIMEOUT | DATAEND | RXRDY | TXRQ;
    unsigned stops = 0, untouched = 0;
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        ndst *t = machine(true);
        CHECK_EQ(rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_SD, &ram(8192, false)->b), 0);
        host(t, 0);
        for (unsigned w = 0; w < 4; w++)
            CHECK_EQ(cmd(t, 8, 0x1A0u + w) & events, RESPEND);
        unsigned rep = cases[i].rep;
        if (rep == 5)
            sd_init(t);
        if (rep == 6 || rep == 7)
            CHECK_EQ(cmd(t, 55, 0) & events, RESPEND);
        if (rep == 6)
            CHECK_EQ(cmd(t, ACMD | 41, 0x40FF8000u) & events, RESPEND);
        uint32_t before[4];
        for (unsigned w = 0; w < 4; w++) {
            before[w] = resp(t, w);
            for (unsigned prev = 0; prev < w; prev++)
                CHECK(before[w] != before[prev]);
        }
        const uint32_t previous_command = r7(t, SD(0), 2);
        const uint32_t st = cmd(t, (rep << 8) | cases[i].index, cases[i].arg);
        const char *why = rl_nds_stop_reason(t->m);
        if (cases[i].stop) {
            if (why && strcmp(why, cases[i].stop) == 0)
                stops |= 1u << rep;
            bool unchanged = (st & events) == 0 && r7(t, SD(0), 2) == previous_command;
            for (unsigned w = 0; w < 4; w++)
                unchanged &= resp(t, w) == before[w];
            if (unchanged)
                untouched |= 1u << rep;
        } else {
            CHECK(why == NULL);
            CHECK_EQ(st & events, RESPEND);
            CHECK_EQ(resp(t, 0), cases[i].reply[0]);
            for (unsigned w = 1; w < 4; w++)
                CHECK_EQ(resp(t, w), rep == 6 ? cases[i].reply[w] : before[w - 1]);
        }
        rl_sched_destroy(t->s);
        rl_nds_destroy(t->m);
    }
    CHECK_EQ(stops, 0x6);
    CHECK_EQ(untouched, 0x6);
}

TEST(sd_backend_write_failure_does_not_report_a_successful_transfer)
{
    ndst *t = machine(true);
    ramdev *sd = ram(8192, true);
    CHECK_EQ(rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_SD, &sd->b), 0);
    sd_init(t);
    const uint32_t data_timeout = 1u << 19;
    const uint32_t events = RESPEND | DATAEND | RXRDY | CMDTIMEOUT | data_timeout;
    w7(t, SD(0x20), 4, ~data_timeout);
    sd->fail_write = true;
    CHECK_EQ(cmd(t, 24, 512) & (RESPEND | TXRQ), RESPEND | TXRQ);
    for (unsigned i = 0; i < 256; i++)
        w7(t, SD(0x30), 2, 0x9BC4);
    advance(t, 20000);
    CHECK_EQ(status(t) & events, RESPEND | data_timeout);
    CHECK_EQ(r7(t, SD(0x2C), 4), 0x202000u);
    CHECK_EQ(r7(t, IF2, 4) & NDS_IE2_SDMMC, NDS_IE2_SDMMC);
    CHECK_EQ(get16(sd->data + 512), 0);
    CHECK_EQ(cmd(t, 13, 1u << 16) & events, RESPEND);
    CHECK_EQ(resp(t, 0) >> 9 & 0xF, 4);
    sd->fail_write = false;
    CHECK_EQ(cmd(t, 24, 512) & (RESPEND | TXRQ), RESPEND | TXRQ);
    for (unsigned i = 0; i < 256; i++)
        w7(t, SD(0x30), 2, 0x9BC4);
    advance(t, 20000);
    CHECK_EQ(status(t) & events, RESPEND | DATAEND);
    CHECK_EQ(sd->write_calls, 1);
    CHECK_EQ(get16(sd->data + 512), 0x9BC4u);
}

TEST(sd_backend_read_failure_reports_an_error_without_publishing_a_block)
{
    ndst *t = machine(true);
    ramdev *sd = ram(8192, false);
    CHECK_EQ(rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_SD, &sd->b), 0);
    sd_init(t);
    const uint32_t data_timeout = 1u << 19;
    const uint32_t events = RESPEND | DATAEND | RXRDY | TXRQ | CMDTIMEOUT | data_timeout;
    sd->fail_read = true;
    w7(t, SD(0x20), 4, ~data_timeout);
    CHECK_EQ(cmd(t, 17, 512) & events, RESPEND | data_timeout);
    CHECK_EQ(r7(t, SD(0x2C), 4), 0x102000);
    CHECK_EQ(r7(t, IF2, 4) & NDS_IE2_SDMMC, NDS_IE2_SDMMC);
    CHECK_EQ(cmd(t, 13, 1u << 16) & events, RESPEND);
    CHECK_EQ(resp(t, 0) >> 9 & 0xF, 4);
    sd->fail_read = false;
    CHECK_EQ(cmd(t, 17, 512) & events, RESPEND | RXRDY | DATAEND);
    CHECK_EQ(r7(t, SD(0x30), 2), 0x0807);
}

static void data32(ndst *t);

TEST(sd_second_read_block_failure_does_not_publish_more_data)
{
    ndst *t = machine(true);
    ramdev *sd = ram(8192, false);
    CHECK_EQ(rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_SD, &sd->b), 0);
    sd_init(t);
    data32(t);
    w7(t, SD(0x08), 2, 0x100);
    w7(t, SD(0x0A), 2, 3);
    w7(t, SD(0x108), 2, 3);
    const uint32_t timeout = 1u << 19;
    const uint32_t events = RESPEND | DATAEND | RXRDY | TXRQ | CMDTIMEOUT | timeout;
    w7(t, SD(0x20), 4, ~timeout);
    CHECK_EQ(cmd(t, 18, 0) & events, RESPEND | RXRDY);
    CHECK_EQ(r7(t, SD(0x108), 2), 3);
    for (unsigned i = 0; i < 127; ++i) {
        uint32_t byte = i * 4u & 0xFFu;
        CHECK_EQ(r7(t, SD(0x10C), 4), byte * 0x01010101u + 0x03020100u);
    }
    sd->fail_read = true;
    ack(t, RXRDY);
    CHECK_EQ(r7(t, SD(0x10C), 4), 0xFFFEFDFCu);
    CHECK_EQ(r7(t, SD(0x108), 2), 2);
    advance(t, 20000);
    CHECK_EQ(status(t) & events, RESPEND | timeout);
    CHECK_EQ(r7(t, SD(0x100), 2) & 0x100, 0);
    CHECK_EQ(r7(t, SD(0x2C), 4), 0x102000);
    CHECK_EQ(r7(t, IF2, 4) & NDS_IE2_SDMMC, NDS_IE2_SDMMC);
    sd->fail_read = false;
    ack(t, RESPEND | timeout);
    advance(t, 20000);
    CHECK_EQ(status(t) & events, 0);
    CHECK_EQ(r7(t, SD(0x108), 2), 2);
    CHECK_EQ(r7(t, SD(0x100), 2) & 0x100, 0);
    CHECK_EQ(cmd(t, 13, 1u << 16) & events, RESPEND);
    CHECK_EQ(resp(t, 0), 0x00080900u);
}

TEST(sd_explicit_read_without_a_data_packet_times_out_after_the_response)
{
    ndst *t = machine(true);
    CHECK_EQ(rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_SD, &ram(8192, false)->b), 0);
    sd_init(t);
    const uint32_t data_timeout = 1u << 19;
    const uint32_t nrcs = 1u << 20;
    const uint32_t events = RESPEND | DATAEND | RXRDY | TXRQ | CMDTIMEOUT | data_timeout;
    w7(t, SD(0x20), 4, ~data_timeout);
    w7(t, SD(0x28), 2, 0x00F0);
    ack(t, 0xFFFFFFFFu);
    w7(t, SD(0x04), 4, 1u << 16);
    w7(t, SD(0x00), 2, 0x1C0D);
    advance(t, 800);
    CHECK_EQ(status(t) & events, RESPEND);
    CHECK_EQ(resp(t, 0) >> 9 & 0xF, 4);
    CHECK_EQ(r7(t, SD(0x2C), 4), 0x2000);
    advance(t, 300);
    CHECK_EQ(status(t) & events, RESPEND);
    advance(t, 500);
    CHECK_EQ(status(t) & events, RESPEND | data_timeout);
    CHECK_EQ(r7(t, SD(0x2C), 4), 0x2000 | nrcs);
    CHECK_EQ(r7(t, IF2, 4) & NDS_IE2_SDMMC, NDS_IE2_SDMMC);
    CHECK_EQ(cmd(t, 13, 1u << 16) & events, RESPEND);
    CHECK_EQ(r7(t, SD(0x2C), 4), 0x2000);
}

TEST(sd_clock_gates_command_and_data_completion)
{
    ndst *t = machine(true);
    rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_SD, &fat_image(false)->b);
    sd_init(t);
    w7(t, 0x04004004u, 2, 0x186);
    CHECK_EQ(cmd(t, 17, 0) & (RESPEND | DATAEND | CMDTIMEOUT), 0);
    w7(t, 0x04004004u, 2, 0x187);
    advance(t, 800);
    CHECK_EQ(status(t) & (RESPEND | DATAEND), RESPEND);
    w7(t, 0x04004004u, 2, 0x186);
    advance(t, 20000);
    CHECK_EQ(status(t) & (DATAEND | RXRDY), 0);
    w7(t, 0x04004004u, 2, 0x187);
    advance(t, 20000);
    CHECK_EQ(status(t) & (DATAEND | RXRDY), DATAEND | RXRDY);
}

TEST(sd_init_sequence_answers_with_relifts_card_registers)
{
    ndst *t = machine(true);
    rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_SD, &fat_image(false)->b);
    host(t, 0);
    CHECK(status(t) & 1u << 5);
    CHECK(status(t) & 1u << 7);
    CHECK_EQ(cmd(t, 0, 0) & RESPEND, RESPEND);
    CHECK_EQ(cmd(t, 8, 0x1AA) & (RESPEND | CMDTIMEOUT), RESPEND);
    CHECK_EQ(resp(t, 0), 0x1AA);
    CHECK_EQ(cmd(t, 1, 0) & CMDTIMEOUT, CMDTIMEOUT);
    CHECK(r7(t, SD(0x2C), 4) & 0x10000);
    CHECK_EQ(cmd(t, 55, 0) & RESPEND, RESPEND);
    CHECK(resp(t, 0) & 1u << 5);
    cmd(t, ACMD | 41, 0x40FF8000u);
    CHECK(resp(t, 0) & 0x80000000u);
    CHECK_EQ(resp(t, 0) & 0x40000000u, 0);
    cmd(t, 2, 0);
    CHECK_EQ(resp(t, 3) & 0xFFFF, ('R' << 8) | 'L');
    CHECK_EQ(resp(t, 2) >> 24, 'R');
    CHECK_EQ(resp(t, 2) & 0xFF, 'D');
    cmd(t, 3, 0);
    CHECK_EQ(resp(t, 0) >> 16, 1);
    cmd(t, 9, 1u << 16);
    CHECK_EQ(resp(t, 3) >> 22 & 3, 0);
    CHECK_EQ(resp(t, 2) >> 8 & 0xF, 9);
    cmd(t, 7, 1u << 16);
    cmd(t, 13, 1u << 16);
    CHECK_EQ(resp(t, 0) >> 9 & 0xF, 4);
    cmd(t, 55, 1u << 16);
    cmd(t, ACMD | 6, 2);
    CHECK(resp(t, 0) & 1u << 5);
}

TEST(sd_irq_mask_preserves_pending_flags_and_edges_across_halves)
{
    const uint32_t allowed = 0x8B7F031Du;
    const uint32_t events = RESPEND | DATAEND | RXRDY;
    ndst *t = machine(true);
    CHECK_EQ(rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_SD, &fat_image(false)->b), 0);
    sd_init(t);
    w7(t, SD(0x20), 4, UINT32_MAX);
    CHECK_EQ(r7(t, SD(0x20), 4), allowed);
    for (unsigned bit = 0; bit < 32; bit++) {
        const uint32_t mask = 1u << bit;
        w7(t, SD(0x20), 4, mask);
        CHECK_EQ(r7(t, SD(0x20), 4), allowed & mask);
    }
    w7(t, SD(0x20), 4, UINT32_MAX);
    w7(t, IF2, 4, NDS_IE2_SDMMC);
    CHECK_EQ(cmd(t, 17, 0) & events, events);
    CHECK_EQ(r7(t, IF2, 4) & NDS_IE2_SDMMC, 0);
    w7(t, SD(0x20), 2, UINT16_MAX & ~RESPEND);
    CHECK_EQ(r7(t, IF2, 4) & NDS_IE2_SDMMC, NDS_IE2_SDMMC);
    w7(t, IF2, 4, NDS_IE2_SDMMC);
    w7(t, SD(0x22), 2, UINT16_MAX & ~(RXRDY >> 16));
    CHECK_EQ(r7(t, IF2, 4) & NDS_IE2_SDMMC, 0);
    CHECK_EQ(status(t) & events, events);
    ack(t, RESPEND);
    CHECK_EQ(status(t) & events, DATAEND | RXRDY);
    CHECK_EQ(r7(t, IF2, 4) & NDS_IE2_SDMMC, 0);
    w7(t, SD(0x22), 2, UINT16_MAX);
    w7(t, SD(0x22), 2, UINT16_MAX & ~(RXRDY >> 16));
    CHECK_EQ(r7(t, IF2, 4) & NDS_IE2_SDMMC, NDS_IE2_SDMMC);
    CHECK_EQ(status(t) & events, DATAEND | RXRDY);
}

TEST(a_command_while_one_is_busy_is_an_illegal_access)
{
    ndst *t = machine(true);
    rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_SD, &fat_image(false)->b);
    host(t, 0);
    ack(t, 0xFFFFFFFFu);
    w7(t, SD(0x00), 2, 0);
    CHECK(status(t) & 1u << 30);
    w7(t, SD(0x00), 2, 0);
    CHECK(status(t) & 0x80000000u);
    advance(t, 20000);
    CHECK(status(t) & 1u << 29);
}

TEST(single_block_read_through_fifo16_gives_the_mbr)
{
    ndst *t = machine(true);
    rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_SD, &fat_image(false)->b);
    sd_init(t);
    uint32_t st = cmd(t, 17, 0);
    CHECK(st & RESPEND);
    CHECK(st & RXRDY);
    CHECK(st & DATAEND);
    uint8_t got[512];
    for (unsigned i = 0; i < 256; i++)
        put16(got + 2 * i, r7(t, SD(0x30), 2));
    CHECK_EQ(got[0x1FE], 0x55);
    CHECK_EQ(got[0x1FF], 0xAA);
    CHECK_EQ(got[0x1BE + 4], 0x01);
    CHECK_EQ(get32(got + 0x1BE + 8), 64);
    cmd(t, 17, 109 * 512);
    char text[16] = {0};
    for (unsigned i = 0; i < 8; i++)
        put16((uint8_t *)text + 2 * i, r7(t, SD(0x30), 2));
    CHECK_EQ(memcmp(text, hello, sizeof hello - 1), 0);
}

static void data32(ndst *t)
{
    w7(t, SD(0xD8), 2, 2);
    w7(t, SD(0x100), 2, 2);
    w7(t, SD(0x104), 2, 0x200);
}

TEST(sd_fifo32_retains_a_full_block_loaded_before_the_write_command)
{
    ndst *t = machine(true);
    ramdev *sd = ram(8192, true);
    CHECK_EQ(rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_SD, &sd->b), 0);
    sd_init(t);
    data32(t);
    for (unsigned i = 0; i < 128; i++)
        w7(t, SD(0x10C), 4, 0x37CB0000u | i);
    advance(t, 20000);
    CHECK_EQ(status(t) & DATAEND, 0);
    CHECK_EQ(sd->write_calls, 0);
    CHECK_EQ(cmd(t, 24, 0) & (RESPEND | DATAEND), RESPEND | DATAEND);
    CHECK_EQ(sd->write_calls, 1);
    for (unsigned i = 0; i < 128; i++)
        CHECK_EQ(get32(sd->data + i * 4), 0x37CB0000u | i);
}

TEST(multi_block_write_and_read_through_fifo32_with_the_automatic_stop)
{
    ndst *t = machine(true);
    ramdev *r = fat_image(false);
    rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_SD, &r->b);
    sd_init(t);
    data32(t);
    w7(t, SD(0x08), 2, 0x100);
    w7(t, SD(0x0A), 2, 3);
    w7(t, SD(0x108), 2, 3);
    uint32_t st = cmd(t, 25, 1000 * 512);
    CHECK(st & TXRQ);
    for (unsigned b = 0; b < 3; b++) {
        for (unsigned i = 0; i < 128; i++)
            w7(t, SD(0x10C), 4, 0xA5000000u | b << 16 | i);
        advance(t, 20000);
    }
    CHECK(status(t) & DATAEND);
    for (unsigned b = 0; b < 3; b++)
        CHECK_EQ(get32(r->data + (1000 + b) * 512 + 4 * 5), 0xA5000000u | b << 16 | 5);
    cmd(t, 13, 1u << 16);
    CHECK_EQ(resp(t, 0) >> 9 & 0xF, 4);
    w7(t, SD(0x0A), 2, 2);
    st = cmd(t, 18, 1001 * 512);
    CHECK(st & RXRDY);
    CHECK(r7(t, SD(0x100), 2) & 0x100);
    for (unsigned b = 0; b < 2; b++) {
        for (unsigned i = 0; i < 128; i++)
            CHECK_EQ(r7(t, SD(0x10C), 4), 0xA5000000u | (b + 1) << 16 | i);
        advance(t, 20000);
    }
    CHECK(status(t) & DATAEND);
    cmd(t, 55, 1u << 16);
    w7(t, SD(0x26), 2, 4);
    w7(t, SD(0x104), 2, 4);
    cmd(t, ACMD | 22, 0);
    CHECK_EQ(r7(t, SD(0x10C), 4), 0x03000000u);
}

TEST(sd_fifo32_multiblock_write_counts_only_committed_blocks_after_error)
{
    ndst *t = machine(true);
    ramdev *sd = ram(8192, true);
    CHECK_EQ(rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_SD, &sd->b), 0);
    sd_init(t);
    data32(t);
    w7(t, SD(0x08), 2, 0x100);
    w7(t, SD(0x0A), 2, 3);
    w7(t, SD(0x108), 2, 3);
    const uint32_t timeout = 1u << 19;
    const uint32_t events = RESPEND | RXRDY | DATAEND | TXRQ | CMDTIMEOUT | timeout;
    w7(t, SD(0x20), 4, ~timeout);
    CHECK_EQ(cmd(t, 25, 512) & events, RESPEND | TXRQ);
    CHECK_EQ(r7(t, SD(0x108), 2), 3);
    ack(t, TXRQ);
    for (unsigned i = 0; i < 128; i++)
        w7(t, SD(0x10C), 4, 0xC8220000u | i);
    advance(t, 20000);
    CHECK_EQ(status(t) & events, RESPEND | TXRQ);
    CHECK_EQ(r7(t, SD(0x108), 2), 2);
    CHECK_EQ(sd->write_calls, 1);
    for (unsigned i = 0; i < 128; i++)
        CHECK_EQ(get32(sd->data + 512 + i * 4), 0xC8220000u | i);
    ack(t, TXRQ);
    sd->fail_write = true;
    for (unsigned i = 0; i < 128; i++)
        w7(t, SD(0x10C), 4, 0xD8A30000u | i);
    advance(t, 20000);
    CHECK_EQ(status(t) & events, RESPEND | timeout);
    CHECK_EQ(r7(t, SD(0x2C), 4), 0x202000u);
    CHECK_EQ(r7(t, IF2, 4) & NDS_IE2_SDMMC, NDS_IE2_SDMMC);
    sd->fail_write = false;
    ack(t, RESPEND | timeout);
    for (unsigned i = 0; i < 128; i++)
        w7(t, SD(0x10C), 4, 0xE9340000u | i);
    advance(t, 20000);
    CHECK_EQ(status(t) & events, 0);
    CHECK_EQ(r7(t, SD(0x108), 2), 2);
    CHECK_EQ(sd->write_calls, 1);
    for (unsigned i = 0; i < 128; i++) {
        CHECK_EQ(get32(sd->data + 512 + i * 4), 0xC8220000u | i);
        CHECK_EQ(get32(sd->data + 1024 + i * 4), 0);
        CHECK_EQ(get32(sd->data + 1536 + i * 4), 0);
    }
    CHECK_EQ(cmd(t, 13, 1u << 16) & events, RESPEND);
    CHECK_EQ(resp(t, 0), 0x00080900u);
    CHECK_EQ(cmd(t, 55, 1u << 16) & events, RESPEND);
    w7(t, SD(0x26), 2, 4);
    w7(t, SD(0x104), 2, 4);
    CHECK_EQ(cmd(t, ACMD | 22, 0) & events, RESPEND | RXRDY | DATAEND);
    CHECK_EQ(r7(t, SD(0x10C), 4), 0x01000000u);
}

TEST(sdmmc_fifo32_block_counter_is_a_progress_gauge_not_a_transfer_limit)
{
    ndst *t = machine(true);
    ramdev *r = fat_image(false);
    rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_SD, &r->b);
    sd_init(t);
    w7(t, SD(0x108), 2, 0xFFFE);
    CHECK_EQ(r7(t, SD(0x108), 2), 0xFFFE);
    CHECK_EQ(cmd(t, 17, 0) & (RXRDY | DATAEND), RXRDY | DATAEND);
    for (unsigned i = 0; i < 256; ++i)
        r7(t, SD(0x30), 2);
    CHECK_EQ(r7(t, SD(0x108), 2), 0xFFFE);

    data32(t);
    w7(t, SD(0x08), 2, 0x100);
    w7(t, SD(0x0A), 2, 3);
    w7(t, SD(0x108), 2, 2);
    CHECK(cmd(t, 25, 1000 * 512) & TXRQ);
    for (unsigned b = 0; b < 3; ++b) {
        CHECK_EQ(r7(t, SD(0x108), 2), b ? 1 : 2);
        for (unsigned i = 0; i < 128; ++i)
            w7(t, SD(0x10C), 4, 0xDE000000u | (b << 16) | i);
        advance(t, 20000);
        CHECK_EQ(r7(t, SD(0x108), 2), 1);
        CHECK_EQ(status(t) & DATAEND, b == 2 ? DATAEND : 0);
    }

    w7(t, SD(0x108), 2, 4);
    CHECK(cmd(t, 18, 1000 * 512) & RXRDY);
    for (unsigned b = 0; b < 3; ++b) {
        CHECK_EQ(status(t) & (RXRDY | DATAEND), RXRDY | (b == 2 ? DATAEND : 0));
        CHECK_EQ(r7(t, SD(0x108), 2), 4 - b);
        for (unsigned i = 0; i < 127; ++i)
            CHECK_EQ(r7(t, SD(0x10C), 4), 0xDE000000u | (b << 16) | i);
        CHECK_EQ(r7(t, SD(0x108), 2), 4 - b);
        CHECK_EQ(r7(t, SD(0x10C), 4), 0xDE000000u | (b << 16) | 127);
        CHECK_EQ(r7(t, SD(0x108), 2), 3 - b);
        advance(t, 20000);
    }
    CHECK(status(t) & DATAEND);
}

TEST(a_larger_card_is_sdhc_with_block_addresses)
{
    ndst *t = machine(true);
    rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_SD, &ram(0x800000, false)->b);
    uint32_t ocr = sd_init(t);
    CHECK(ocr & 0x40000000u);
    CHECK_EQ(cmd(t, 7, 0) & CMDTIMEOUT, CMDTIMEOUT);
    cmd(t, 9, 1u << 16);
    CHECK_EQ(resp(t, 3) >> 22 & 3, 1);
    CHECK_EQ((resp(t, 1) >> 8 & 0x3FFFFF) + 1, 0x800000u / 1024);
    cmd(t, 7, 1u << 16);
    cmd(t, 17, 0x700001);
    uint32_t w = r7(t, SD(0x30), 2);
    CHECK_EQ(w & 0xFF, (uint8_t)(0x700001u * 7));
    CHECK_EQ(cmd(t, 17, 0x800000) & DATAEND, 0);
    CHECK(resp(t, 0) & 0x80000000u);
}

TEST(sdhc_read_and_write_commands_share_the_same_sector_addresses)
{
    ndst *t = machine(true);
    ramdev *disk = ram(1024, true);
    disk->b.sectors = 0x800000u;
    CHECK_EQ(rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_SD, &disk->b), 0);
    CHECK(sd_init(t) & 0x40000000u);
    const unsigned lba = 513;
    memset(disk->data + (lba - 1u) * 512u, 0x2D, 512);
    memset(disk->data + (lba + 2u) * 512u, 0x6B, 512);
    CHECK(cmd(t, 24, lba) & TXRQ);
    for (unsigned i = 0; i < 256; i++)
        w7(t, SD(0x30), 2, 0x2000u + i);
    advance(t, 20000);
    CHECK(status(t) & DATAEND);
    CHECK_EQ(get16(disk->data + lba * 512u), 0x2000u);
    CHECK(cmd(t, 17, lba) & RXRDY);
    for (unsigned i = 0; i < 256; i++)
        CHECK_EQ(r7(t, SD(0x30), 2), 0x2000u + i);

    w7(t, SD(0x08), 2, 0x100);
    w7(t, SD(0x0A), 2, 2);
    CHECK(cmd(t, 25, lba) & TXRQ);
    for (unsigned b = 0; b < 2; b++) {
        for (unsigned i = 0; i < 256; i++)
            w7(t, SD(0x30), 2, 0x3400u + b * 0x100u + i);
        advance(t, 20000);
        CHECK_EQ(status(t) & DATAEND, b ? DATAEND : 0);
        if (!b)
            CHECK(status(t) & TXRQ);
    }
    CHECK_EQ(disk->write_calls, 3);
    for (unsigned i = 0; i < 256; i++) {
        CHECK_EQ(get16(disk->data + (lba - 1u) * 512u + i * 2), 0x2D2Du);
        CHECK_EQ(get16(disk->data + (lba + 2u) * 512u + i * 2), 0x6B6Bu);
    }
    w7(t, SD(0x0A), 2, 2);
    CHECK(cmd(t, 18, lba) & RXRDY);
    for (unsigned b = 0; b < 2; b++) {
        for (unsigned i = 0; i < 256; i++) {
            uint32_t expected = 0x3400u + b * 0x100u + i;
            CHECK_EQ(r7(t, SD(0x30), 2), expected);
            CHECK_EQ(get16(disk->data + (lba + b) * 512u + i * 2), expected);
        }
        advance(t, 20000);
    }
    CHECK(status(t) & DATAEND);
}

TEST(emmc_cmd23_bounds_multiblock_reads_and_writes_without_host_autostop)
{
    ndst *t = machine(true);
    ramdev *disk = ram(32, true);
    CHECK_EQ(rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_EMMC, &disk->b), 0);
    emmc_init(t);
    data32(t);
    w7(t, SD(0x08), 2, 0);
    w7(t, SD(0x0A), 2, 9);
    w7(t, SD(0x108), 2, 9);
    const uint32_t mask = RESPEND | CMDTIMEOUT;
    memset(disk->data + 7 * 512, 0xA7, 512);
    CHECK_EQ(cmd(t, 13, 1u << 16) & mask, RESPEND);
    CHECK_EQ(resp(t, 0), 0x900);
    CHECK_EQ(cmd(t, 23, 2) & mask, RESPEND);
    CHECK_EQ(resp(t, 0), 0x900);
    CHECK_EQ(cmd(t, 25, 5 * 512) & (mask | TXRQ), RESPEND | TXRQ);
    for (unsigned b = 0; b < 2; ++b) {
        ack(t, TXRQ);
        for (unsigned i = 0; i < 128; ++i)
            w7(t, SD(0x10C), 4, 0xA5100000u | b << 12 | i);
        advance(t, 20000);
        CHECK_EQ(status(t) & (DATAEND | TXRQ), b ? DATAEND : TXRQ);
    }
    CHECK_EQ(disk->write_calls, 2);
    for (unsigned i = 0; i < 512; ++i)
        CHECK_EQ(disk->data[7 * 512 + i], 0xA7);

    CHECK_EQ(cmd(t, 23, 2) & mask, RESPEND);
    CHECK_EQ(cmd(t, 18, 5 * 512) & (mask | RXRDY | DATAEND), RESPEND | RXRDY);
    for (unsigned b = 0; b < 2; ++b) {
        CHECK_EQ(status(t) & (RXRDY | DATAEND), RXRDY | (b ? DATAEND : 0));
        ack(t, RXRDY);
        for (unsigned i = 0; i < 128; ++i)
            CHECK_EQ(r7(t, SD(0x10C), 4), 0xA5100000u | b << 12 | i);
        advance(t, 20000);
    }
    CHECK_EQ(status(t) & (RXRDY | DATAEND), DATAEND);
    CHECK_EQ(cmd(t, 13, 1u << 16) & mask, RESPEND);
    CHECK_EQ(resp(t, 0), 0x900);
}

TEST(port_select_reaches_the_emmc_and_its_ext_csd)
{
    ndst *t = machine(true);
    ramdev *disk = fat_image(true);
    CHECK_EQ(rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_EMMC, &disk->b), 0);
    host(t, 0);
    CHECK_EQ(cmd(t, 0, 0) & (RESPEND | CMDTIMEOUT), CMDTIMEOUT);
    CHECK_EQ(status(t) & 1u << 5, 0);
    emmc_init(t);
    CHECK_EQ(r7(t, SD(0x02), 2), 0x201);
    CHECK_EQ(r7(t, SD(0xF8), 2) & 4, 4);
    static const struct {
        uint32_t arg;
        uint8_t hs;
        uint8_t error;
    } switches[] = {
        {0x03B70100u, 0, 0},    {0x03B70200u, 0, 0x80}, {0x01B70100u, 0, 0x80}, {0x03B90100u, 1, 0},
        {0x03B98000u, 1, 0x80}, {0x03B60100u, 1, 0x80}, {0x03C00100u, 1, 0x80}, {0x02B90100u, 0, 0},
        {0x01B90100u, 1, 0},    {0x03BB0000u, 1, 0},    {0x03BB0100u, 1, 0x80}, {0x00000000u, 1, 0},
        {0x00000001u, 1, 0x80}, {0x07B90000u, 1, 0x80},
    };
    uint8_t ext[512] = {[192] = 2, [194] = 2, [196] = 1, [504] = 1};
    for (unsigned i = 0; i < 4; ++i)
        ext[212 + i] = (uint8_t)(disk->b.sectors >> (8 * i));
    for (unsigned i = 0; i <= sizeof switches / sizeof switches[0]; ++i) {
        if (i < sizeof switches / sizeof switches[0]) {
            CHECK_EQ(cmd(t, 0x506, switches[i].arg) & (RESPEND | CMDTIMEOUT), RESPEND);
            CHECK_EQ(resp(t, 0), 0x900);
            CHECK_EQ(cmd(t, 13, 1u << 16) & RESPEND, RESPEND);
            CHECK_EQ(resp(t, 0), 0x900u | switches[i].error);
            ext[185] = switches[i].hs;
        } else {
            emmc_init(t);
            ext[185] = 0;
        }
        CHECK_EQ(cmd(t, 8, 0) & (RESPEND | RXRDY), RESPEND | RXRDY);
        CHECK_EQ(resp(t, 0), 0x900);
        for (unsigned at = 0; at < sizeof ext; at += 2)
            CHECK_EQ(r7(t, SD(0x30), 2), get16(ext + at));
    }
    cmd(t, 17, 0);
    uint8_t mbr[512];
    for (unsigned i = 0; i < 256; i++)
        put16(mbr + 2 * i, r7(t, SD(0x30), 2));
    CHECK_EQ(get16(mbr + 0x1FE), 0xAA55);
    CHECK_EQ(get32(mbr + 0x1CE + 8), 4064);
    w7(t, SD(0x02), 2, 0x400);
    CHECK_EQ(cmd(t, 13, 1u << 16) & CMDTIMEOUT, CMDTIMEOUT);
}

TEST(ndma_start_mode_08h_moves_a_block_from_fifo32)
{
    ndst *t = machine(true);
    rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_SD, &fat_image(false)->b);
    sd_init(t);
    data32(t);
    for (unsigned i = 0; i < 128; i++)
        w7(t, 0x02000000u + 4 * i, 4, 0);
    w7(t, NDMA7(0), 4, SD(0x10C));
    w7(t, NDMA7(1), 4, 0x02000000u);
    w7(t, NDMA7(2), 4, 128);
    w7(t, NDMA7(3), 4, 128);
    w7(t, NDMA7(6), 4, 0x80000000u | 0x8u << 24 | 2u << 13 | 7u << 16);
    cmd(t, 17, 64 * 512);
    advance(t, 20000);
    CHECK_EQ(r7(t, NDMA7(6), 4) & 0x80000000u, 0);
    CHECK_EQ(r7(t, 0x02000000u, 4), 0x54903CEBu);
    CHECK_EQ(r7(t, 0x020001FCu, 4) >> 16, 0xAA55);
    CHECK_EQ(r7(t, SD(0x100), 2) & 0x100, 0);
}

TEST(sd_detach_aborts_started_fifo32_ndma_without_overwriting_guest_ram)
{
    ndst *t = machine(true);
    CHECK_EQ(rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_SD, &ram(8192, false)->b), 0);
    sd_init(t);
    data32(t);
    const uint32_t dst = 0x02000100u;
    const uint32_t sentinel = 0xF10B4A97u;
    w7(t, dst, 4, sentinel);
    w7(t, dst + 4, 4, sentinel);
    w7(t, NDMA7(0), 4, SD(0x10C));
    w7(t, NDMA7(1), 4, dst);
    w7(t, NDMA7(2), 4, 2);
    w7(t, NDMA7(3), 4, 2);
    w7(t, NDMA7(4), 4, 0xFFFF);
    w7(t, NDMA7(6), 4, 0xC8004000u);
    CHECK(cmd(t, 17, 0) & RXRDY);
    CHECK_EQ(r7(t, dst, 4), 0x03020100u);
    CHECK_EQ(r7(t, dst + 4, 4), sentinel);
    CHECK(r7(t, NDMA7(6), 4) & 0x80000000u);
    w7(t, dst + 8, 4, sentinel);
    w7(t, NDMA7(7), 4, SD(0x10C));
    w7(t, NDMA7(8), 4, dst + 8);
    w7(t, NDMA7(9), 4, 1);
    w7(t, NDMA7(10), 4, 1);
    w7(t, NDMA7(13), 4, 0x88004000u);
    CHECK(r7(t, NDMA7(13), 4) & 0x80000000u);
    CHECK_EQ(rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_SD, NULL), 0);
    advance(t, 200000);
    const uint32_t after = status(t);
    CHECK_EQ(r7(t, dst, 4), 0x03020100u);
    CHECK_EQ(r7(t, dst + 4, 4), sentinel);
    CHECK_EQ(r7(t, dst + 8, 4), sentinel);
    CHECK_EQ(after & (1u << 21), 0);
    CHECK_EQ(r7(t, 0x04000214u, 4) & (1u << 28), 0);
    CHECK_EQ(r7(t, NDMA7(6), 4) & 0x80000000u, 0);
    CHECK(r7(t, NDMA7(13), 4) & 0x80000000u);
}

TEST(the_nand_check_takes_a_plain_mbr_and_fat_and_refuses_random_bytes)
{
    char err[256] = "";
    ramdev *good = fat_image(true);
    CHECK_EQ(rl_nds_nand_check(&good->b, err, sizeof err), 0);
    ramdev *bad = ram(8192, true);
    uint32_t x = 12345;
    for (size_t i = 0; i < 8192u * 512; i++) {
        x = x * 1103515245u + 12345u;
        bad->data[i] = (uint8_t)(x >> 16);
    }
    bad->data[0x1FE] = 0x13;
    CHECK_EQ(rl_nds_nand_check(&bad->b, err, sizeof err), -1);
    CHECK_EQ(strncmp(err, "relift needs a decrypted NAND image: no MBR signature", 53), 0);
    bad->data[0x1FE] = 0x55;
    bad->data[0x1FF] = 0xAA;
    CHECK_EQ(rl_nds_nand_check(&bad->b, err, sizeof err), -1);
    CHECK_EQ(strncmp(err, "relift needs a decrypted NAND image: ", 37), 0);
    good->data[64 * 512 + 0x0D] = 3;
    CHECK_EQ(rl_nds_nand_check(&good->b, err, sizeof err), -1);
    CHECK(strstr(err, "FAT boot sector") != NULL);

    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "nds_nand_XXXXXX"));
    char path[PATH_MAX];
    snprintf(path, sizeof path, "%s/nand.bin", dir.path);
    CHECK(rl_file_save_complete(rl_file_save_write(path, bad->data, 8192u * 512)));
    CHECK(rl_nds_blockdev_open(path, RL_NDS_STORAGE_EMMC, err, sizeof err) == NULL);
    CHECK_EQ(strncmp(err, "relift needs a decrypted NAND image: ", 37), 0);
    rl_nds_blockdev *sd = rl_nds_blockdev_open(path, RL_NDS_STORAGE_SD, err, sizeof err);
    CHECK(sd != NULL);
    CHECK_EQ(sd->sectors, 8192);
    sd->close(sd);
    ram_close(&bad->b);
    ram_close(&good->b);
}

TEST(emmc_decrypted_image_persists_exact_sector_without_exposing_footer)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "nds_emmc_image_XXXXXX"));
    char path[PATH_MAX], err[256] = "";
    snprintf(path, sizeof path, "%s/nand.bin", dir.path);
    ramdev *seed = fat_image(false);
    const uint32_t at = 8190u * 512u;
    for (unsigned i = 0; i < 256; i++) {
        put16(seed->data + at + i * 2, (uint16_t)(0x5100u | i));
        put16(seed->data + at + 512 + i * 2, (uint16_t)(0x6200u | i));
    }
    const uint8_t footer[] = {0x41, 0xAD, 0x32, 0xD7, 0x5B};
    CHECK(rl_file_save_complete(rl_file_save_write(path, seed->data, 8192u * 512u)));
    FILE *file = fopen(path, "ab");
    CHECK(file != NULL);
    CHECK_EQ(fwrite(footer, 1, sizeof footer, file), sizeof footer);
    CHECK_EQ(fclose(file), 0);
    ram_close(&seed->b);

    ndst *t = machine(true);
    rl_nds_blockdev *d = rl_nds_blockdev_open(path, RL_NDS_STORAGE_EMMC, err, sizeof err);
    CHECK(d != NULL);
    CHECK_EQ(d->sectors, 8192);
    CHECK_EQ(rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_EMMC, d), 0);
    emmc_init(t);
    CHECK_EQ(cmd(t, 17, at) & (RXRDY | DATAEND), RXRDY | DATAEND);
    for (unsigned i = 0; i < 256; i++)
        CHECK_EQ(r7(t, SD(0x30), 2), 0x5100u | i);
    CHECK_EQ(cmd(t, 24, at) & (TXRQ | DATAEND), TXRQ);
    for (unsigned i = 0; i < 256; i++)
        w7(t, SD(0x30), 2, 0x7300u | (255u - i));
    advance(t, 20000);
    const uint32_t data_timeout = 1u << 19;
    CHECK_EQ(status(t) & (DATAEND | data_timeout), DATAEND);
    CHECK_EQ(rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_EMMC, NULL), 0);

    d = rl_nds_blockdev_open(path, RL_NDS_STORAGE_EMMC, err, sizeof err);
    CHECK(d != NULL);
    CHECK_EQ(d->sectors, 8192);
    CHECK_EQ(rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_EMMC, d), 0);
    emmc_init(t);
    CHECK_EQ(cmd(t, 17, at) & (RXRDY | DATAEND), RXRDY | DATAEND);
    for (unsigned i = 0; i < 256; i++)
        CHECK_EQ(r7(t, SD(0x30), 2), 0x7300u | (255u - i));
    CHECK_EQ(cmd(t, 17, at + 512) & (RXRDY | DATAEND), RXRDY | DATAEND);
    for (unsigned i = 0; i < 256; i++)
        CHECK_EQ(r7(t, SD(0x30), 2), 0x6200u | i);
    CHECK_EQ(cmd(t, 17, at + 1024) & (RXRDY | DATAEND), 0);
    CHECK_EQ(rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_EMMC, NULL), 0);

    file = fopen(path, "rb");
    CHECK(file != NULL);
    CHECK_EQ(fseek(file, 8192L * 512L, SEEK_SET), 0);
    uint8_t saved[sizeof footer];
    CHECK_EQ(fread(saved, 1, sizeof saved, file), sizeof saved);
    CHECK_EQ(memcmp(saved, footer, sizeof footer), 0);
    CHECK_EQ(fgetc(file), EOF);
    CHECK_EQ(fclose(file), 0);
}

TEST(sd_truncated_host_image_does_not_publish_a_zero_block)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "nds_truncated_sd_XXXXXX"));
    char path[PATH_MAX];
    snprintf(path, sizeof path, "%s/sd.img", dir.path);
    uint8_t data[1024];
    memset(data, 0x6C, sizeof data);
    CHECK(rl_file_save_complete(rl_file_save_write(path, data, sizeof data)));
    char err[256] = "";
    rl_nds_blockdev *dev = rl_nds_blockdev_open(path, RL_NDS_STORAGE_SD, err, sizeof err);
    CHECK(dev != NULL);
    ndst *t = machine(true);
    CHECK_EQ(rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_SD, dev), 0);
    sd_init(t);
    CHECK_EQ(cmd(t, 17, 512) & (RXRDY | DATAEND), RXRDY | DATAEND);
    for (unsigned i = 0; i < 256; i++)
        CHECK_EQ(r7(t, SD(0x30), 2), 0x6C6Cu);
    FILE *short_image = fopen(path, "wb");
    CHECK(short_image != NULL);
    CHECK_EQ(fwrite(data, 1, 512, short_image), 512);
    CHECK_EQ(fclose(short_image), 0);
    const uint32_t data_timeout = 1u << 19;
    const uint32_t events = RESPEND | DATAEND | RXRDY | CMDTIMEOUT | data_timeout;
    CHECK_EQ(cmd(t, 17, 512) & events, RESPEND | data_timeout);
    CHECK_EQ(r7(t, SD(0x2C), 4), 0x102000u);
    CHECK_EQ(rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_SD, NULL), 0);
}

TEST(an_image_file_is_read_and_written_in_place)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "nds_sdimg_XXXXXX"));
    char path[PATH_MAX];
    snprintf(path, sizeof path, "%s/sd.img", dir.path);
    ramdev *img = fat_image(false);
    CHECK(rl_file_save_complete(rl_file_save_write(path, img->data, 8192u * 512)));
    char err[256] = "";
    rl_nds_blockdev *d = rl_nds_blockdev_open(path, RL_NDS_STORAGE_SD, err, sizeof err);
    CHECK(d != NULL);
    ndst *t = machine(true);
    rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_SD, d);
    sd_init(t);
    cmd(t, 24, 2000 * 512);
    for (unsigned i = 0; i < 256; i++)
        w7(t, SD(0x30), 2, 0x1234 + i);
    advance(t, 40000);
    CHECK(status(t) & DATAEND);
    CHECK_EQ(rl_nds_dsi_storage_flush(t->m), 0);
    FILE *f = fopen(path, "rb");
    CHECK(f != NULL);
    uint8_t sec[512];
    CHECK_EQ(fseek(f, 2000L * 512, SEEK_SET), 0);
    CHECK_EQ(fread(sec, 1, 512, f), 512);
    fclose(f);
    CHECK_EQ(get16(sec + 2 * 7), 0x1234 + 7);
    ram_close(&img->b);
}

static void write_file(const char *dir, const char *name, const void *data, size_t n)
{
    char path[PATH_MAX];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    CHECK(rl_file_save_complete(rl_file_save_write(path, data, n)));
}

/** @brief The geometry of the FAT32 volume of a folder SD card. */
typedef struct vol {
    rl_nds_blockdev *d;
    uint32_t part, spc, fat, data, root;
} vol;

static void vol_open(vol *v, rl_nds_blockdev *d)
{
    uint8_t s[512];
    v->d = d;
    CHECK_EQ(d->read(d, 0, 1, s), 0);
    CHECK_EQ(s[0x1BE + 4], 0x0C);
    v->part = get32(s + 0x1BE + 8);
    CHECK_EQ(d->read(d, v->part, 1, s), 0);
    CHECK_EQ(get16(s + 0x1FE), 0xAA55);
    CHECK_EQ(memcmp(s + 0x52, "FAT32   ", 8), 0);
    v->spc = s[0x0D];
    v->fat = v->part + get16(s + 0x0E);
    v->data = v->fat + s[0x10] * get32(s + 0x24);
    v->root = get32(s + 0x2C);
}

static uint32_t cl_lba(const vol *v, uint32_t c) { return v->data + (c - 2) * v->spc; }

/** @brief The root folder's entry with short name sfn (its offset in the first root sector), or -1. */
static int find(const vol *v, const char *sfn, uint8_t *sec)
{
    v->d->read(v->d, cl_lba(v, v->root), 1, sec);
    for (int at = 0; at < 512; at += 32)
        if (!memcmp(sec + at, sfn, 11))
            return at;
    return -1;
}

static bool host_text(const char *dir, const char *name, const char *want)
{
    char path[PATH_MAX], got[64] = {0};
    snprintf(path, sizeof path, "%s/%s", dir, name);
    FILE *f = fopen(path, "rb");
    if (!f)
        return false;
    size_t n = fread(got, 1, sizeof got - 1, f);
    fclose(f);
    return n == strlen(want) && !memcmp(got, want, n);
}

TEST(a_host_folder_is_a_fat32_card_and_takes_the_programs_writes_back)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "nds_sdfold_XXXXXX"));
    write_file(dir.path, "hello.txt", "hi there", 8);
    char sub[PATH_MAX];
    snprintf(sub, sizeof sub, "%s/Long Folder Name", dir.path);
    CHECK_EQ(mkdir(sub, 0755), 0);
    static uint8_t big[40000];
    for (size_t i = 0; i < sizeof big; i++)
        big[i] = (uint8_t)(i * 13);
    write_file(sub, "a.bin", big, sizeof big);
    char err[256] = "";
    rl_nds_blockdev *d = rl_nds_blockdev_open(dir.path, RL_NDS_STORAGE_SD, err, sizeof err);
    CHECK(d != NULL);
    CHECK(d->sectors > 0x400000u);
    vol v;
    vol_open(&v, d);
    uint8_t sec[512], data[512];
    int at = find(&v, "HELLO   TXT", sec);
    CHECK(at >= 0);
    CHECK_EQ(sec[at + 12], 0x18);
    CHECK_EQ(get32(sec + at + 28), 8);
    uint32_t hc = get16(sec + at + 26) | get16(sec + at + 20) << 16;
    CHECK_EQ(d->read(d, cl_lba(&v, hc), 1, data), 0);
    CHECK_EQ(memcmp(data, "hi there", 8), 0);
    at = find(&v, "LONGFO~1   ", sec);
    CHECK(at >= 32);
    CHECK_EQ(sec[at - 32 + 11], 0x0F);
    CHECK_EQ(sec[at + 11], 0x10);
    uint32_t dc = get16(sec + at + 26) | get16(sec + at + 20) << 16;
    CHECK_EQ(d->read(d, cl_lba(&v, dc), 1, data), 0);
    CHECK_EQ(memcmp(data, ".          ", 11), 0);
    CHECK_EQ(memcmp(data + 64, "A       BIN", 11), 0);
    uint32_t ac = get16(data + 64 + 26) | get16(data + 64 + 20) << 16;
    CHECK_EQ(d->read(d, cl_lba(&v, ac) + 64, 1, data), 0);
    CHECK_EQ(data[5], (uint8_t)((64 * 512 + 5) * 13));

    ndst *t = machine(true);
    rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_SD, d);
    CHECK(sd_init(t) & 0x40000000u);
    cmd(t, 24, cl_lba(&v, hc));
    const char *up = "HI THERE";
    for (unsigned i = 0; i < 256; i++)
        w7(t, SD(0x30), 2, i < 4 ? get16((const uint8_t *)up + 2 * i) : 0);
    advance(t, 40000);
    CHECK(status(t) & DATAEND);
    CHECK_EQ(rl_nds_dsi_storage_flush(t->m), 0);
    CHECK(host_text(dir.path, "hello.txt", "hi there"));
    rl_nds_blockdev *again = rl_nds_blockdev_open(dir.path, RL_NDS_STORAGE_SD, err, sizeof err);
    CHECK(again != NULL);
    CHECK_EQ(again->read(again, cl_lba(&v, hc), 1, data), 0);
    CHECK_EQ(memcmp(data, "HI THERE", 8), 0);
    again->close(again);

    uint32_t free_c = 100;
    memset(data, 0, sizeof data);
    memcpy(data, "abcde", 5);
    CHECK_EQ(d->write(d, cl_lba(&v, free_c), 1, data), 0);
    uint8_t fat[512];
    CHECK_EQ(d->read(d, v.fat, 1, fat), 0);
    put32(fat + 4 * free_c, 0x0FFFFFFF);
    CHECK_EQ(d->write(d, v.fat, 1, fat), 0);
    at = find(&v, "HELLO   TXT", sec);
    int slot = at;
    while (slot < 512 && sec[slot])
        slot += 32;
    CHECK(slot < 512);
    memcpy(sec + slot, "NEW     TXT", 11);
    sec[slot + 11] = 0x20;
    put16(sec + slot + 26, free_c);
    put32(sec + slot + 28, 5);
    sec[at] = 0xE5;
    CHECK_EQ(d->write(d, cl_lba(&v, v.root), 1, sec), 0);
    CHECK_EQ(d->flush(d), 0);
    again = rl_nds_blockdev_open(dir.path, RL_NDS_STORAGE_SD, err, sizeof err);
    CHECK(again != NULL);
    vol saved;
    vol_open(&saved, again);
    CHECK(find(&saved, "HELLO   TXT", sec) < 0);
    CHECK(find(&saved, "NEW     TXT", sec) >= 0);
    CHECK_EQ(again->read(again, cl_lba(&saved, free_c), 1, data), 0);
    CHECK_EQ(memcmp(data, "abcde", 5), 0);
    again->close(again);
    char gone[PATH_MAX];
    snprintf(gone, sizeof gone, "%s/hello.txt", dir.path);
    struct stat st;
    CHECK_EQ(stat(gone, &st), 0);
    snprintf(gone, sizeof gone, "%s/a.bin", sub);
    CHECK_EQ(stat(gone, &st), 0);
    CHECK_EQ(st.st_size, sizeof big);
    CHECK_EQ(d->read(d, cl_lba(&v, free_c), 1, data), 0);
    CHECK_EQ(memcmp(data, "abcde", 5), 0);
}

TEST(a_nand_folder_has_the_twl_partitions_and_passes_the_check)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "nds_nandf_XXXXXX"));
    char sub[PATH_MAX];
    snprintf(sub, sizeof sub, "%s/main", dir.path);
    CHECK_EQ(mkdir(sub, 0755), 0);
    write_file(sub, "x.txt", "main", 4);
    char err[256] = "";
    rl_nds_blockdev *d = rl_nds_blockdev_open(dir.path, RL_NDS_STORAGE_EMMC, err, sizeof err);
    CHECK(d != NULL);
    CHECK_EQ(d->sectors, 0x78000);
    uint8_t s[512];
    CHECK_EQ(d->read(d, 0, 1, s), 0);
    CHECK_EQ(get32(s + 0x1BE + 8), 0x877);
    CHECK_EQ(get32(s + 0x1BE + 12), 0x66F89);
    CHECK_EQ(get32(s + 0x1CE + 8), 0x6784D);
    CHECK_EQ(s[0x1BE + 4], 0x06);
    CHECK_EQ(d->read(d, 0x877, 1, s), 0);
    CHECK_EQ(memcmp(s + 3, "TWL     ", 8), 0);
    CHECK_EQ(s[0x0D], 0x20);
    CHECK_EQ(get16(s + 0x16), 0x34);
    CHECK_EQ(d->read(d, 0x877 + 1 + 2 * 0x34, 1, s), 0);
    CHECK_EQ(memcmp(s, "X       TXT", 11), 0);
    CHECK_EQ(s[12], 0x18);
    d->close(d);
}

/** @brief A DSi machine with the eMMC selected, and key slot 3 applied. */
static ndst *aes_machine(void)
{
    ndst *t = machine(true);
    rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_EMMC, &fat_image(true)->b);
    host(t, 1);
    return t;
}

TEST(aes_key_slot_3_ctr_passes_emmc_data_through_unchanged)
{
    ndst *t = aes_machine();
    for (unsigned i = 0; i < 12; i++)
        w7(t, AES_KEY3 + 4 * i, 4, 0x11111111u * i);
    CHECK_EQ(r7(t, AES_KEY3, 4), 0);
    w7(t, AES_CNT, 4, 1u << 24 | 3u << 26);
    w7(t, AES_BLKCNT, 4, 2u << 16);
    w7(t, AES_CNT, 4, 0x80000000u | 1u << 30 | 2u << 28 | 3u << 26);
    CHECK(r7(t, AES_CNT, 4) & 0x80000000u);
    emmc_init(t);
    data32(t);
    w7(t, NDMA7(0), 4, SD(0x10C));
    w7(t, NDMA7(1), 4, AES_WRFIFO);
    w7(t, NDMA7(2), 4, 8);
    w7(t, NDMA7(3), 4, 8);
    w7(t, NDMA7(6), 4, 0x80000000u | 0x8u << 24 | 2u << 13 | 2u << 10 | 3u << 16);
    cmd(t, 17, 64 * 512);
    advance(t, 20000);
    CHECK_EQ(r7(t, AES_CNT, 4) & 0x80000000u, 0);
    CHECK_EQ(r7(t, AES_CNT, 4) >> 5 & 0x1F, 8);
    CHECK_EQ(r7(t, AES_RDFIFO, 4), 0x54903CEBu);
    CHECK_EQ(r7(t, AES_RDFIFO, 4), 0x46545345u);
    CHECK_EQ(r7(t, IF2, 4) & 0x1000, 0x1000);
    CHECK(rl_nds_stop_reason(t->m) == NULL);
}

static unsigned stops;

static void count_stop(void *user, const char *why)
{
    (void)user;
    (void)why;
    stops++;
}

TEST(aes_with_another_key_slot_ccm_or_away_from_the_emmc_stops_with_a_named_report)
{
    ndst *t = aes_machine();
    stops = 0;
    rl_nds_set_stop_hook(t->m, count_stop, NULL);
    w7(t, AES_CNT, 4, 1u << 24 | 0u << 26);
    w7(t, AES_BLKCNT, 4, 1u << 16);
    w7(t, AES_CNT, 4, 0x80000000u | 2u << 28);
    CHECK_EQ(stops, 1);
    const char *why = rl_nds_stop_reason(t->m);
    CHECK(why && strstr(why, "AES_CNT (0x04004400") && strstr(why, "AES-CTR with key slot 0"));
    CHECK_EQ(r7(t, AES_CNT, 4) & 0x80000000u, 0);

    t = aes_machine();
    w7(t, AES_CNT, 4, 1u << 24 | 3u << 26);
    w7(t, AES_CNT, 4, 0x80000000u | 0u << 28 | 3u << 26);
    why = rl_nds_stop_reason(t->m);
    CHECK(why && strstr(why, "AES-CCM decrypt with key slot 3"));

    t = aes_machine();
    w7(t, AES_CNT, 4, 1u << 24 | 3u << 26);
    w7(t, AES_CNT, 4, 0x80000000u | 1u << 28 | 3u << 26);
    why = rl_nds_stop_reason(t->m);
    CHECK(why && strstr(why, "AES-CCM encrypt"));

    t = aes_machine();
    w7(t, SD(0x02), 2, 0x400);
    w7(t, AES_CNT, 4, 1u << 24 | 3u << 26);
    w7(t, AES_CNT, 4, 0x80000000u | 2u << 28 | 3u << 26);
    why = rl_nds_stop_reason(t->m);
    CHECK(why && strstr(why, "key slot 3") && strstr(why, "eMMC port is not selected"));
}

TEST(aes_and_sdmmc_registers_close_with_scfg_ext7_bits_17_and_18)
{
    ndst *t = aes_machine();
    rl_nds_dsi_set_ext(t->m, 0x8307F100u, 0x93FFFB06u & ~(3u << 17));
    w7(t, AES_CNT, 4, 0x80000000u | 2u << 28);
    CHECK_EQ(r7(t, AES_CNT, 4), 0);
    CHECK(rl_nds_stop_reason(t->m) == NULL);
    CHECK_EQ(r7(t, SD(0x02), 2), 0);
    rl_nds_dsi_set_ext(t->m, 0x8307F100u, 0x93FFFB06u);
    CHECK_EQ(r7(t, SD(0x02), 2), 0x201);
    w7(t, AES_CNT, 4, 2u << 14);
    CHECK_EQ(r7(t, AES_CNT, 4), 2u << 14);
}

TEST(sd_insertion_does_not_make_an_old_empty_slot_command_reach_the_new_card)
{
    ndst *t = machine(true);
    host(t, 0);
    const uint32_t busy = 1u << 30;
    const uint32_t events = busy | RESPEND | CMDTIMEOUT;
    w7(t, SD(0x04), 4, 0x1AA);
    w7(t, SD(0x00), 2, 8);
    advance(t, 800);
    CHECK_EQ(status(t) & events, busy);
    CHECK_EQ(rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_SD, &ram(8192, false)->b), 0);
    CHECK_EQ(status(t) & (events | 0x20u), busy | 0x20u);
    advance(t, 20000);
    CHECK_EQ(status(t) & events, CMDTIMEOUT);
    CHECK_EQ(resp(t, 0), 0);
    CHECK_EQ(cmd(t, 8, 0x1AA) & events, RESPEND);
    CHECK_EQ(resp(t, 0), 0x1AA);
}

TEST(sd_card_replacement_discards_the_previous_cards_queued_write)
{
    ndst *t = machine(true);
    ramdev *old = ram(8192, true);
    CHECK_EQ(rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_SD, &old->b), 0);
    sd_init(t);
    CHECK_EQ(cmd(t, 24, 0) & (RESPEND | TXRQ), RESPEND | TXRQ);
    for (unsigned i = 0; i < 256; i++)
        w7(t, SD(0x30), 2, 0xBEADu);
    CHECK_EQ(old->write_calls, 0);
    CHECK_EQ(old->data[0], 0);

    ramdev *next = ram(8192, true);
    memset(next->data, 0x55, 512);
    CHECK_EQ(rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_SD, &next->b), 0);
    advance(t, 20000);
    const uint32_t stale = status(t);
    CHECK_EQ(next->write_calls, 0);
    CHECK_EQ(get16(next->data), 0x5555u);
    CHECK_EQ(stale & (DATAEND | RXRDY | TXRQ), 0);

    sd_init(t);
    CHECK_EQ(cmd(t, 24, 0) & (RESPEND | TXRQ), RESPEND | TXRQ);
    for (unsigned i = 0; i < 256; i++)
        w7(t, SD(0x30), 2, 0xA15Cu);
    advance(t, 20000);
    CHECK_EQ(status(t) & DATAEND, DATAEND);
    CHECK_EQ(next->write_calls, 1);
    CHECK_EQ(get16(next->data), 0xA15Cu);
}

TEST(sd_card_ejection_cancels_its_pending_response_after_a_port_change)
{
    ndst *t = machine(true);
    CHECK_EQ(rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_SD, &ram(8192, false)->b), 0);
    sd_init(t);
    const uint32_t before = resp(t, 0);
    ack(t, UINT32_MAX);
    w7(t, SD(4), 4, 1u << 16);
    w7(t, SD(0), 2, 13);
    CHECK(status(t) & (1u << 30));
    w7(t, SD(2), 2, 1);
    CHECK_EQ(rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_SD, NULL), 0);
    advance(t, 20000);
    CHECK_EQ(status(t) & (RESPEND | (1u << 30)), 0);
    CHECK_EQ(resp(t, 0), before);
    CHECK(status(t) & 8);
}

TEST(sd_soft_reset_releases_the_controller_irq_line_for_the_next_event)
{
    ndst *t = machine(true);
    w7(t, SD(0x20), 4, ~0x18u);
    CHECK_EQ(rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_SD, &ram(8192, false)->b), 0);
    CHECK_EQ(status(t) & 0x18, 0x10);
    CHECK_EQ(r7(t, IF2, 4) & NDS_IE2_SDMMC, NDS_IE2_SDMMC);
    w7(t, IF2, 4, NDS_IE2_SDMMC);
    CHECK_EQ(r7(t, IF2, 4) & NDS_IE2_SDMMC, 0);
    w7(t, SD(0xE0), 2, 0);
    CHECK_EQ(status(t) & 0x18, 0);
    w7(t, SD(0xE0), 2, 1);
    CHECK_EQ(rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_SD, NULL), 0);
    CHECK_EQ(status(t) & 0x18, 0x08);
    CHECK_EQ(r7(t, IF2, 4) & NDS_IE2_SDMMC, NDS_IE2_SDMMC);
}

TEST(sd_fifo32_reset_does_not_turn_a_later_mask_write_into_a_fifo_irq)
{
    ndst *t = machine(true);
    data32(t);
    w7(t, SD(0x100), 2, 0x1002);
    w7(t, SD(0x10C), 4, 0x12345678u);
    CHECK_EQ(r7(t, SD(0x100), 2) & 0x200, 0x200);
    w7(t, IF2, 4, NDS_IE2_SDMMC);
    w7(t, SD(0xE0), 2, 0);
    CHECK_EQ(r7(t, IF2, 4) & NDS_IE2_SDMMC, 0);
    w7(t, SD(0xE0), 2, 1);
    w7(t, SD(0x20), 4, ~0u);
    CHECK_EQ(r7(t, IF2, 4) & NDS_IE2_SDMMC, 0);
    w7(t, SD(0x10C), 4, 0xDEADBEEFu);
    w7(t, SD(0x100), 2, 0x1402);
    CHECK_EQ(r7(t, IF2, 4) & NDS_IE2_SDMMC, NDS_IE2_SDMMC);
}

TEST(sd_fifo16_reads_zero_during_reset_and_rewinds_retained_data)
{
    ndst *t = machine(true);
    CHECK_EQ(rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_SD, &ram(8192, false)->b), 0);
    sd_init(t);
    CHECK_EQ(cmd(t, 17, 0) & (RXRDY | DATAEND), RXRDY | DATAEND);
    CHECK_EQ(r7(t, SD(0x30), 2), 0x0100u);
    const uint32_t underrun = 1u << 21;
    w7(t, SD(0x20), 4, ~underrun);
    w7(t, SD(0xE0), 2, 0);
    CHECK_EQ(r7(t, SD(0x30), 2), 0);
    CHECK_EQ(status(t) & underrun, 0);
    CHECK_EQ(r7(t, IF2, 4) & NDS_IE2_SDMMC, 0);
    w7(t, SD(0xE0), 2, 1);
    CHECK_EQ(r7(t, SD(0x30), 2), 0x0100u);
    CHECK_EQ(r7(t, SD(0x30), 2), 0x0302u);
}

TEST(sd_held_reset_suppresses_card_switch_events_but_not_presence)
{
    ndst *t = machine(true);
    w7(t, SD(0x20), 4, ~0x18u);
    w7(t, SD(0xE0), 2, 0);
    CHECK_EQ(rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_SD, &ram(8192, false)->b), 0);
    CHECK_EQ(status(t) & 0x338, 0x20);
    CHECK_EQ(r7(t, IF2, 4) & NDS_IE2_SDMMC, 0);
    w7(t, SD(0xE0), 2, 1);
    CHECK_EQ(status(t) & 0x338, 0x20);
    CHECK_EQ(r7(t, IF2, 4) & NDS_IE2_SDMMC, 0);
    CHECK_EQ(rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_SD, NULL), 0);
    CHECK_EQ(status(t) & 0x38, 0x08);
    CHECK_EQ(r7(t, IF2, 4) & NDS_IE2_SDMMC, NDS_IE2_SDMMC);
}

TEST(sd_card_insert_and_soft_reset_set_and_clear_the_irq_flags)
{
    ndst *t = machine(true);
    w7(t, 0x04000218u, 4, 0x100);
    w7(t, SD(0x20), 4, ~(uint32_t)0x18);
    rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_SD, &fat_image(false)->b);
    CHECK(status(t) & 0x10);
    CHECK_EQ(r7(t, IF2, 4) & 0x100, 0x100);
    w7(t, SD(0xE0), 2, 0);
    CHECK_EQ(status(t) & 0x18, 0);
    CHECK_EQ(r7(t, SD(0x2C), 4), 0x2000);
    CHECK_EQ(r7(t, SD(0x28), 2), 0x40EE);
    w7(t, SD(0xE0), 2, 1);
    rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_SD, NULL);
    CHECK(status(t) & 0x08);
    CHECK_EQ(status(t) & 0x20, 0);
}

TEST(sd_data0_busy_belongs_to_the_selected_port)
{
    ndst *t = machine(true);
    ramdev *sd = ram(8192, true);
    CHECK_EQ(rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_SD, &sd->b), 0);
    CHECK_EQ(rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_EMMC, &ram(8192, false)->b), 0);
    sd_init(t);
    CHECK_EQ(cmd(t, 24, 0) & (RESPEND | TXRQ), RESPEND | TXRQ);
    for (unsigned i = 0; i < 256; i++)
        w7(t, SD(0x30), 2, 0x47B2);
    const uint32_t data0 = 1u << 23;
    CHECK_EQ(status(t) & data0, 0);
    w7(t, SD(0x02), 2, 0x401);
    CHECK_EQ(status(t) & data0, data0);
    w7(t, SD(0x02), 2, 0x400);
    CHECK_EQ(status(t) & data0, 0);
    advance(t, 20000);
    CHECK_EQ(status(t) & (data0 | DATAEND), data0 | DATAEND);
    CHECK_EQ(sd->write_calls, 1);
    CHECK_EQ(get16(sd->data), 0x47B2);
}

TEST(sd_write_protect_bits_report_each_backend_with_opposite_polarity)
{
    ndst *t = machine(true);
    CHECK_EQ(r7(t, SD(0xF6), 2), 0);
    CHECK_EQ(status(t) & 0x80, 0);
    CHECK_EQ(rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_SD, &ram(8192, false)->b), 0);
    ramdev *emmc = ram(8192, false);
    emmc->b.readonly = true;
    CHECK_EQ(rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_EMMC, &emmc->b), 0);
    CHECK_EQ(status(t) & 0x80, 0x80);
    CHECK_EQ(r7(t, SD(0xF6), 2), 1);
    w7(t, SD(0x02), 2, 0x401);
    CHECK_EQ(status(t) & 0x80, 0x80);
    CHECK_EQ(r7(t, SD(0xF6), 2), 1);
    CHECK_EQ(rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_EMMC, &ram(8192, false)->b), 0);
    CHECK_EQ(r7(t, SD(0xF6), 2), 0);
    ramdev *sd = ram(8192, false);
    sd->b.readonly = true;
    CHECK_EQ(rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_SD, &sd->b), 0);
    CHECK_EQ(status(t) & 0x80, 0);
    CHECK_EQ(r7(t, SD(0xF6), 2), 0);
}

static void check_write_protect(ndst *t, bool emmc)
{
    ramdev *d = fat_image(false);
    d->b.readonly = true;
    int slot = emmc ? RL_NDS_STORAGE_EMMC : RL_NDS_STORAGE_SD;
    CHECK_EQ(rl_nds_dsi_attach_storage(t->m, slot, &d->b), 0);
    if (emmc)
        emmc_init(t);
    else
        sd_init(t);
    const uint32_t at = 109u * 512u;
    const uint32_t events = RESPEND | TXRQ | DATAEND;
    CHECK_EQ(cmd(t, 24, at) & events, RESPEND);
    CHECK_EQ(resp(t, 0) & (1u << 26), 1u << 26);
    CHECK_EQ(cmd(t, 17, at) & (RXRDY | DATAEND), RXRDY | DATAEND);
    CHECK_EQ(r7(t, SD(0x30), 2), 0x6548);
    CHECK_EQ(r7(t, SD(0x30), 2), 0x6C6C);
    for (unsigned i = 2; i < 256; i++)
        (void)r7(t, SD(0x30), 2);
    CHECK_EQ(rl_nds_dsi_attach_storage(t->m, slot, NULL), 0);
}

TEST(sd_and_emmc_write_protect_blocks_fifo_write_but_keeps_reads_live)
{
    ndst *t = machine(true);
    check_write_protect(t, false);
    check_write_protect(t, true);
}

TEST(sd_data_ctl_requires_both_mode_bits_and_masks_reserved_bits)
{
    for (unsigned select = 0; select < 4; select++) {
        ndst *t = machine(true);
        ramdev *card = ram(8192, true);
        for (unsigned i = 0; i < 512; i++)
            card->data[i] = (uint8_t)i;
        CHECK_EQ(rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_SD, &card->b), 0);
        sd_init(t);
        unsigned ctl = (select & 1) << 1;
        unsigned irq = select & 2;
        w7(t, SD(0xD8), 2, (0xFFFFu & ~2u) | ctl);
        w7(t, SD(0x100), 2, irq);
        w7(t, SD(0x104), 2, 512);
        CHECK_EQ(r7(t, SD(0xD8), 2), 0x1030u | ctl);
        w7(t, SD(0xD8), 2, ctl);
        CHECK_EQ(r7(t, SD(0xD8), 2), 0x1010u | ctl);
        CHECK_EQ(cmd(t, 17, 0) & (RXRDY | DATAEND), RXRDY | DATAEND);
        if (select != 3) {
            CHECK_EQ(r7(t, SD(0x10C), 4), 0);
            for (unsigned i = 0; i < 512; i += 2)
                CHECK_EQ(r7(t, SD(0x30), 2), ((i + 1) & 255u) << 8 | (i & 255u));
        } else {
            CHECK_EQ(r7(t, SD(0x30), 2), 0);
            for (unsigned i = 0; i < 512; i += 4)
                CHECK_EQ(r7(t, SD(0x10C), 4), 0x03020100u + 0x01010101u * (i & 255u));
        }
        CHECK_EQ(cmd(t, 24, 512) & (TXRQ | DATAEND), TXRQ);
        if (select != 3) {
            w7(t, SD(0x10C), 4, UINT32_MAX);
            for (unsigned i = 0; i < 512; i += 2)
                w7(t, SD(0x30), 2, 0x5D00u | (i >> 1));
        } else {
            w7(t, SD(0x30), 2, UINT16_MAX);
            for (unsigned i = 0; i < 512; i += 4)
                w7(t, SD(0x10C), 4, 0x5D005D00u | (i >> 1) | (((i >> 1) + 1) << 16));
        }
        advance(t, 20000);
        CHECK_EQ(status(t) & (DATAEND | (1u << 19)), DATAEND);
        CHECK_EQ(card->write_calls, 1);
        for (unsigned i = 0; i < 256; i++)
            CHECK_EQ(get16(card->data + 512 + i * 2), 0x5D00u | i);
    }
}

TEST(sd_scfg_aperture_and_clock_are_independent)
{
    const uint32_t clk7 = 0x04004004u, ext7 = 0x04004008u;
    ndst *t = machine(true);
    CHECK_EQ(rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_SD, &fat_image(false)->b), 0);
    sd_init(t);
    const uint32_t ext = r7(t, ext7, 4);
    CHECK_EQ(ext & (1u << 18), 1u << 18);
    w7(t, SD(0x04), 4, 0x29A55AA5u);
    w7(t, ext7, 4, ext & ~(1u << 18));
    CHECK_EQ(r7(t, SD(0x04), 4), 0);
    w7(t, SD(0x04), 4, 0x46B77CC7u);
    w7(t, ext7, 4, ext);
    CHECK_EQ(r7(t, SD(0x04), 4), 0x29A55AA5u);
    const uint32_t clk = r7(t, clk7, 2);
    CHECK_EQ(clk & 1, 1);
    ack(t, UINT32_MAX);
    w7(t, SD(0x04), 4, 1u << 16);
    w7(t, SD(0), 2, 13);
    advance(t, 60);
    w7(t, clk7, 2, clk & ~1u);
    CHECK_EQ(r7(t, SD(0x04), 4), 1u << 16);
    advance(t, 20000);
    CHECK_EQ(status(t) & RESPEND, 0);
    w7(t, clk7, 2, clk);
    advance(t, 100);
    CHECK_EQ(status(t) & RESPEND, 0);
    advance(t, 300);
    CHECK_EQ(status(t) & RESPEND, RESPEND);
}

TEST(sd_held_reset_keeps_stop_and_card_options_at_their_defaults)
{
    ndst *t = machine(true);
    w7(t, SD(0xE0), 2, 0);
    w7(t, SD(0x08), 2, 0x101);
    w7(t, SD(0x24), 2, 0x701);
    w7(t, SD(0x28), 2, 0x8042);
    w7(t, SD(0x0A), 2, 7);
    CHECK_EQ(r7(t, SD(0x08), 2), 0);
    CHECK_EQ(r7(t, SD(0x24), 2), 0x201);
    CHECK_EQ(r7(t, SD(0x28), 2), 0x40EE);
    CHECK_EQ(r7(t, SD(0x0A), 2), 7);
    w7(t, SD(0xE0), 2, 1);
    CHECK_EQ(r7(t, SD(0x08), 2), 0);
    CHECK_EQ(r7(t, SD(0x24), 2), 0x201);
    CHECK_EQ(r7(t, SD(0x28), 2), 0x40EE);
    w7(t, SD(0x08), 2, 0x101);
    w7(t, SD(0x24), 2, 0x701);
    w7(t, SD(0x28), 2, 0x8042);
    CHECK_EQ(r7(t, SD(0x08), 2), 0x101);
    CHECK_EQ(r7(t, SD(0x24), 2), 0x701);
    CHECK_EQ(r7(t, SD(0x28), 2), 0xC042);
}

TEST(ds_mode_has_no_sdmmc_or_aes_registers)
{
    ndst *t = machine(false);
    w7(t, SD(0x02), 2, 0x401);
    w7(t, AES_CNT, 4, 0x80000000u | 2u << 28);
    CHECK_EQ(r7(t, SD(0x02), 2), 0);
    CHECK_EQ(r7(t, SD(0x1C), 4), 0);
    CHECK_EQ(r7(t, AES_CNT, 4), 0);
    CHECK(rl_nds_stop_reason(t->m) == NULL);
}
TEST(folder_corrupt_root_cannot_remove_seed_files)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "nds_seed_XXXXXX"));
    write_file(dir.path, "keep.txt", "safe", 4);
    char err[256] = "";
    rl_nds_blockdev *d = rl_nds_blockdev_open(dir.path, RL_NDS_STORAGE_SD, err, sizeof err);
    CHECK(d != NULL);
    vol v;
    vol_open(&v, d);
    uint8_t s[512] = {0};
    CHECK_EQ(d->write(d, cl_lba(&v, v.root), 1, s), 0);
    CHECK_EQ(d->flush(d), 0);
    d->close(d);
    CHECK(host_text(dir.path, "keep.txt", "safe"));
}

#if !defined(_WIN32) && !defined(__wasi__)
TEST(folder_rejects_links_before_import)
{
    T_SCOPED_DIR(dir);
    T_SCOPED_DIR(outside);
    CHECK(t_scoped_dir_make(&dir, "nds_link_XXXXXX"));
    CHECK(t_scoped_dir_make(&outside, "nds_out_XXXXXX"));
    write_file(outside.path, "keep.txt", "safe", 4);
    char path[PATH_MAX], err[256] = "";
    snprintf(path, sizeof path, "%s/link", dir.path);
    CHECK_EQ(symlink(outside.path, path), 0);
    rl_nds_blockdev *d = rl_nds_blockdev_open(dir.path, RL_NDS_STORAGE_SD, err, sizeof err);
    if (d)
        d->close(d);
    CHECK_EQ(unlink(path), 0);
    CHECK(d == NULL);
    CHECK(host_text(outside.path, "keep.txt", "safe"));
}
#endif
TEST(aes_selected_port_is_not_fifo_provenance)
{
    ndst *t = aes_machine();
    w7(t, AES_CNT, 4, 1u << 24 | 3u << 26);
    w7(t, AES_BLKCNT, 4, 1u << 16);
    w7(t, AES_CNT, 4, 0x80000000u | 2u << 28 | 3u << 26);
    w7(t, AES_WRFIFO, 4, 0x1234);
    const char *why = rl_nds_stop_reason(t->m);
    CHECK(why && strstr(why, "eMMC FIFO"));
    CHECK_EQ(r7(t, AES_CNT, 4) & 0x3ff, 0);
}

TEST(folder_rejects_changed_seed_even_if_size_is_unchanged)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "nds_changed_XXXXXX"));
    write_file(dir.path, "keep.txt", "seed", 4);
    char err[256] = "";
    rl_nds_blockdev *d = rl_nds_blockdev_open(dir.path, RL_NDS_STORAGE_SD, err, sizeof err);
    CHECK(d != NULL);
    uint8_t s[512] = {1};
    CHECK_EQ(d->write(d, 100, 1, s), 0);
    CHECK_EQ(d->flush(d), 0);
    d->close(d);
    write_file(dir.path, "keep.txt", "edit", 4);
    d = rl_nds_blockdev_open(dir.path, RL_NDS_STORAGE_SD, err, sizeof err);
    if (d)
        d->close(d);
    CHECK(d == NULL && strstr(err, "seed"));
    CHECK(host_text(dir.path, "keep.txt", "edit"));
}

TEST(folder_rejects_an_unowned_journal_directory)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "nds_owned_XXXXXX"));
    char path[PATH_MAX], err[256] = "";
    snprintf(path, sizeof path, "%s/.relift-sd", dir.path);
    CHECK_EQ(mkdir(path, 0755), 0);
    write_file(path, "keep.txt", "safe", 4);
    rl_nds_blockdev *d = rl_nds_blockdev_open(dir.path, RL_NDS_STORAGE_SD, err, sizeof err);
    if (d)
        d->close(d);
    CHECK(d == NULL);
    CHECK(host_text(path, "keep.txt", "safe"));
}

TEST(folder_pending_or_conflicting_commit_cannot_replace_a_generation)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "nds_pending_XXXXXX"));
    write_file(dir.path, "keep.txt", "safe", 4);
    char path[PATH_MAX], err[256] = "";
    rl_nds_blockdev *d = rl_nds_blockdev_open(dir.path, RL_NDS_STORAGE_SD, err, sizeof err);
    CHECK(d != NULL);
    uint8_t both[1024] = {1}, got[1024];
    both[512] = 2;
    CHECK_EQ(d->write(d, 100, 2, both), 0);
    CHECK_EQ(d->flush(d), 0);
    snprintf(path, sizeof path, "%s/.relift-sd/pending-00000002-00000001", dir.path);
    CHECK_EQ(mkdir(path, 0755), 0);
    write_file(path, "delta", "torn", 4);
    rl_nds_blockdev *other = rl_nds_blockdev_open(dir.path, RL_NDS_STORAGE_SD, err, sizeof err);
    CHECK(other != NULL);
    CHECK_EQ(other->read(other, 100, 2, got), 0);
    CHECK_EQ(memcmp(got, both, sizeof both), 0);
    both[0] = 3;
    both[512] = 4;
    CHECK_EQ(other->write(other, 100, 2, both), 0);
    CHECK_EQ(other->flush(other), 0);
    other->close(other);
    memset(got, 5, sizeof got);
    CHECK_EQ(d->write(d, 100, 2, got), 0);
    CHECK(d->flush(d) != 0);
    d->close(d);
    d = rl_nds_blockdev_open(dir.path, RL_NDS_STORAGE_SD, err, sizeof err);
    CHECK(d != NULL);
    CHECK_EQ(d->read(d, 100, 2, got), 0);
    CHECK_EQ(memcmp(got, both, sizeof both), 0);
    d->close(d);
    CHECK(host_text(path, "delta", "torn"));
    CHECK(host_text(dir.path, "keep.txt", "safe"));
}

#if !defined(_WIN32) && !defined(__wasi__)
TEST(folder_readonly_and_journal_link_swap_cannot_write)
{
    T_SCOPED_DIR(dir);
    T_SCOPED_DIR(outside);
    CHECK(t_scoped_dir_make(&dir, "nds_ro_XXXXXX"));
    CHECK(t_scoped_dir_make(&outside, "nds_ext_XXXXXX"));
    write_file(outside.path, "keep.txt", "safe", 4);
    char path[PATH_MAX], err[256] = "";
    uint8_t s[512] = {1};
    snprintf(path, sizeof path, "%s/.relift-sd", dir.path);
    if (geteuid() != 0) {
        CHECK_EQ(chmod(dir.path, 0555), 0);
        rl_nds_blockdev *ro = rl_nds_blockdev_open(dir.path, RL_NDS_STORAGE_SD, err, sizeof err);
        CHECK_EQ(chmod(dir.path, 0755), 0);
        CHECK(ro && ro->readonly);
        CHECK(ro->write(ro, 1, 1, s) != 0);
        ro->close(ro);
        CHECK(access(path, F_OK) != 0);
    }
    rl_nds_blockdev *d = rl_nds_blockdev_open(dir.path, RL_NDS_STORAGE_SD, err, sizeof err);
    CHECK(d != NULL);
    CHECK_EQ(symlink(outside.path, path), 0);
    CHECK_EQ(d->write(d, 1, 1, s), 0);
    int rc = d->flush(d);
    d->close(d);
    CHECK_EQ(unlink(path), 0);
    CHECK(rc != 0);
    CHECK(host_text(outside.path, "keep.txt", "safe"));
    snprintf(path, sizeof path, "%s/00000001", outside.path);
    CHECK(access(path, F_OK) != 0);
}
#endif

TEST(folder_guest_names_and_reformat_are_only_sectors)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "nds_paths_XXXXXX"));
    char root[PATH_MAX], err[256] = "";
    snprintf(root, sizeof root, "%s/card", dir.path);
    CHECK_EQ(mkdir(root, 0755), 0);
    write_file(dir.path, "keep", "safe", 4);
    write_file(root, "keep", "seed", 4);
    rl_nds_blockdev *d = rl_nds_blockdev_open(root, RL_NDS_STORAGE_SD, err, sizeof err);
    CHECK(d != NULL);
    vol v;
    vol_open(&v, d);
    uint8_t s[512], got[512];
    CHECK(find(&v, "KEEP       ", s) >= 0);
    static const char *const bad[] = {"..", "../keep", "..\\keep", "C:keep", "/keep"};
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
        memcpy(s + 32, s, 32);
        memset(s, 0, 32);
        s[0] = 0x41;
        s[11] = 0x0F;
        for (unsigned j = 0; j < 11; j++)
            s[13] = (uint8_t)((s[13] >> 1) + (s[13] << 7) + s[32 + j]);
        for (size_t j = 0; bad[i][j]; j++)
            put16(s + (j < 5 ? 1 : 4) + j * 2, (uint8_t)bad[i][j]);
        CHECK_EQ(d->write(d, cl_lba(&v, v.root), 1, s), 0);
        CHECK_EQ(d->flush(d), 0);
        CHECK_EQ(d->read(d, cl_lba(&v, v.root), 1, got), 0);
        CHECK_EQ(memcmp(got, s, 512), 0);
        CHECK(host_text(dir.path, "keep", "safe"));
        CHECK(host_text(root, "keep", "seed"));
        memcpy(s, s + 32, 32);
    }
    memset(s, 0, sizeof s);
    CHECK_EQ(d->write(d, 0, 1, s), 0);
    CHECK_EQ(d->write(d, v.fat, 1, s), 0);
    CHECK_EQ(d->flush(d), 0);
    d->close(d);
    CHECK(host_text(root, "keep", "seed"));
    CHECK(host_text(dir.path, "keep", "safe"));
}

TEST(storage_poll_waits_before_retrying_a_failed_flush)
{
    ndst *t = machine(true);
    ramdev *r = ram(16, true);
    CHECK_EQ(rl_nds_dsi_attach_storage(t->m, RL_NDS_STORAGE_SD, &r->b), 0);
    t->m->dd.sd.card[RL_NDS_STORAGE_SD].unflushed = true;
    r->fail_flush = true;
    const uint64_t quiet = 2048;
    advance(t, quiet);
    CHECK_EQ(rl_nds_dsi_storage_poll(t->m, quiet), -1);
    CHECK_EQ(r->flush_calls, 1);
    uint64_t failed_at = nds_now(t->m, RL_NDS_ARM7);
    r->fail_flush = false;
    advance(t, quiet - 64);
    CHECK(nds_now(t->m, RL_NDS_ARM7) - failed_at < quiet);
    CHECK_EQ(rl_nds_dsi_storage_poll(t->m, quiet), 0);
    CHECK_EQ(r->flush_calls, 1);
    advance(t, 64);
    CHECK(nds_now(t->m, RL_NDS_ARM7) - failed_at >= quiet);
    CHECK_EQ(rl_nds_dsi_storage_poll(t->m, quiet), 1);
    CHECK_EQ(r->flush_calls, 2);
    CHECK_EQ(rl_nds_dsi_storage_poll(t->m, quiet), 0);
}

#if defined(__linux__)
#include <dirent.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/wait.h>

static int count_pending(const char *path)
{
    DIR *dir = opendir(path);
    if (!dir)
        return -1;
    int count = 0;
    for (struct dirent *e; (e = readdir(dir));)
        count += !strncmp(e->d_name, "pending-", 8);
    closedir(dir);
    return count;
}

TEST(folder_failed_flush_cleans_its_stage_and_interrupted_flush_replays_old)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "nds_torn_XXXXXX"));
    write_file(dir.path, "keep.txt", "seed", 4);
    char err[256] = "";
    rl_nds_blockdev *d = rl_nds_blockdev_open(dir.path, RL_NDS_STORAGE_SD, err, sizeof err);
    CHECK(d != NULL);
    uint8_t old[1024] = {1}, latest[1024] = {3}, got[1024];
    old[512] = 2;
    latest[512] = 4;
    CHECK_EQ(d->write(d, 100, 2, old), 0);
    CHECK_EQ(d->flush(d), 0);
    CHECK_EQ(d->write(d, 100, 2, latest), 0);
    char store[PATH_MAX];
    snprintf(store, sizeof store, "%s/.relift-sd", dir.path);
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (!pid) {
        struct rlimit limit = {600, 600};
        if (signal(SIGXFSZ, SIG_IGN) == SIG_ERR || setrlimit(RLIMIT_FSIZE, &limit))
            _exit(2);
        for (unsigned retry = 0; retry < 3; retry++)
            if (d->flush(d) == 0 || count_pending(store) != 0)
                _exit(1);
        _exit(0);
    }
    int status_code;
    CHECK_EQ(waitpid(pid, &status_code, 0), pid);
    CHECK(WIFEXITED(status_code) && WEXITSTATUS(status_code) == 0);
    CHECK_EQ(count_pending(store), 0);
    pid = fork();
    CHECK(pid >= 0);
    if (!pid) {
        struct rlimit limit = {16 + 516, 16 + 516};
        if (signal(SIGXFSZ, SIG_DFL) == SIG_ERR || setrlimit(RLIMIT_FSIZE, &limit))
            _exit(2);
        (void)d->flush(d);
        _exit(1);
    }
    CHECK_EQ(waitpid(pid, &status_code, 0), pid);
    CHECK(WIFSIGNALED(status_code) && WTERMSIG(status_code) == SIGXFSZ);
    CHECK_EQ(count_pending(store), 1);
    rl_nds_blockdev *again = rl_nds_blockdev_open(dir.path, RL_NDS_STORAGE_SD, err, sizeof err);
    CHECK(again != NULL);
    CHECK_EQ(again->read(again, 100, 2, got), 0);
    CHECK_EQ(memcmp(got, old, sizeof old), 0);
    again->close(again);
    CHECK_EQ(d->flush(d), 0);
    d->close(d);
    again = rl_nds_blockdev_open(dir.path, RL_NDS_STORAGE_SD, err, sizeof err);
    CHECK(again != NULL);
    CHECK_EQ(again->read(again, 100, 2, got), 0);
    CHECK_EQ(memcmp(got, latest, sizeof latest), 0);
    again->close(again);
    CHECK(host_text(dir.path, "keep.txt", "seed"));
}
#endif

#if !defined(_WIN32) && !defined(__wasi__)
TEST(folder_opens_card_through_host_ancestor_link)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "nds_ancestor_XXXXXX"));
    char path[PATH_MAX], err[256] = "";
    snprintf(path, sizeof path, "%s/parent", dir.path);
    CHECK_EQ(mkdir(path, 0755), 0);
    snprintf(path, sizeof path, "%s/parent/card", dir.path);
    CHECK_EQ(mkdir(path, 0755), 0);
    snprintf(path, sizeof path, "%s/alias", dir.path);
    CHECK_EQ(symlink("parent", path), 0);
    snprintf(path, sizeof path, "%s/alias/card", dir.path);
    rl_nds_blockdev *d = rl_nds_blockdev_open(path, RL_NDS_STORAGE_SD, err, sizeof err);
    CHECK(d != NULL);
    uint8_t sector[512];
    CHECK_EQ(d->read(d, 0, 1, sector), 0);
    CHECK_EQ(sector[510], 0x55);
    CHECK_EQ(sector[511], 0xaa);
    d->close(d);
}

TEST(folder_root_link_with_trailing_separator_is_not_a_card)
{
    T_SCOPED_DIR(dir);
    T_SCOPED_DIR(outside);
    CHECK(t_scoped_dir_make(&dir, "nds_path_XXXXXX"));
    CHECK(t_scoped_dir_make(&outside, "nds_dest_XXXXXX"));
    char link[PATH_MAX], path[PATH_MAX], err[256] = "";
    snprintf(link, sizeof link, "%s/link", dir.path);
    CHECK_EQ(symlink(outside.path, link), 0);
    snprintf(path, sizeof path, "%s/link/", dir.path);
    rl_nds_blockdev *d = rl_nds_blockdev_open(path, RL_NDS_STORAGE_SD, err, sizeof err);
    if (d)
        d->close(d);
    CHECK(d == NULL);
    snprintf(path, sizeof path, "%s/link/.", dir.path);
    d = rl_nds_blockdev_open(path, RL_NDS_STORAGE_SD, err, sizeof err);
    if (d)
        d->close(d);
    CHECK_EQ(unlink(link), 0);
    CHECK(d == NULL);
}
#endif

TEST(folder_refuses_parent_components_in_card_path)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "nds_parent_XXXXXX"));
    char path[PATH_MAX], err[256] = "";
    snprintf(path, sizeof path, "%s/sub", dir.path);
    CHECK_EQ(mkdir(path, 0755), 0);
    snprintf(path, sizeof path, "%s/sub/..", dir.path);
    rl_nds_blockdev *d = rl_nds_blockdev_open(path, RL_NDS_STORAGE_SD, err, sizeof err);
    if (d)
        d->close(d);
    CHECK(d == NULL);
    CHECK(strstr(err, "without following links"));
}

TEST(folder_missing_generation_is_not_a_silent_rewind)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "nds_gap_XXXXXX"));
    char path[PATH_MAX], saved[PATH_MAX], err[256] = "";
    rl_nds_blockdev *d = rl_nds_blockdev_open(dir.path, RL_NDS_STORAGE_SD, err, sizeof err);
    CHECK(d != NULL);
    uint8_t s[512] = {0};
    for (unsigned i = 1; i <= 3; i++) {
        s[0] = (uint8_t)i;
        CHECK_EQ(d->write(d, 100, 1, s), 0);
        CHECK_EQ(d->flush(d), 0);
    }
    d->close(d);
    snprintf(path, sizeof path, "%s/.relift-sd/00000002", dir.path);
    snprintf(saved, sizeof saved, "%s/.relift-sd/pending-lost", dir.path);
    CHECK_EQ(rename(path, saved), 0);
    d = rl_nds_blockdev_open(dir.path, RL_NDS_STORAGE_SD, err, sizeof err);
    if (d)
        d->close(d);
    CHECK(d == NULL);
}

TEST(aes_ndma_from_ram_stops_even_on_emmc_port)
{
    ndst *t = aes_machine();
    w7(t, AES_CNT, 4, 1u << 24 | 3u << 26);
    w7(t, AES_BLKCNT, 4, 1u << 16);
    w7(t, AES_CNT, 4, 0x80000000u | 2u << 28 | 3u << 26);
    w7(t, 0x02000000u, 4, 0x12345678u);
    w7(t, NDMA7(0), 4, 0x02000000u);
    w7(t, NDMA7(1), 4, AES_WRFIFO);
    w7(t, NDMA7(3), 4, 4);
    w7(t, NDMA7(6), 4, 0x90000000u | 2u << 10 | 2u << 16);
    advance(t, 20000);
    CHECK_EQ(r7(t, NDMA7(6), 4) & 0x80000000u, 0);
    const char *why = rl_nds_stop_reason(t->m);
    CHECK(why && strstr(why, "eMMC FIFO"));
    CHECK_EQ(r7(t, AES_CNT, 4) & 0x3ff, 0);
}

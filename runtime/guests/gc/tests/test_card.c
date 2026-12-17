/**
 * @file test_card.c
 * @brief Exercise EXI slot A via the same immediate and DMA operations as CARD.
 */
#include "runner.h"
#include <unistd.h>
#include "gc.h"
#include <stdio.h>
#include <string.h>

#define EXI 0xcc006800u
static void select_a(rl_gc *m, unsigned csr) { rl_gc_write(m, EXI, 4, csr); }
static void send_bytes(rl_gc *m, uint32_t v, unsigned n)
{
    rl_gc_write(m, EXI + 16, 4, v);
    rl_gc_write(m, EXI + 12, 4, (n - 1) * 16 + 5);
}
static void dma(rl_gc *m, int write)
{
    rl_gc_write(m, EXI + 4, 4, 0x5000);
    rl_gc_write(m, EXI + 8, 4, write ? 128 : 512);
    rl_gc_write(m, EXI + 12, 4, write ? 7 : 3);
}

TEST(gc_exi_card_reports_the_mounted_flash_id_in_ipl_sram)
{
    char dir[PATH_MAX], path[PATH_MAX + 32];
    CHECK(t_mkdtemp(dir, sizeof dir, "gc-test-serial-XXXXXX"));
    snprintf(path, sizeof path, "%s/image.raw", dir);
    /* Slot A ID 00..0b, formatted at tick 0x0102030405060708. */
    const uint8_t header[] = { 0xe5, 0x9a, 0x06, 0x4c, 0x17, 0x6f, 0x30, 0x9d, 0x03, 0xe1, 0x9f, 0xff,
                               1, 2, 3, 4, 5, 6, 7, 8 };
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    CHECK_EQ(fwrite(header, 1, sizeof header, f), sizeof header);
    CHECK_EQ(fseek(f, 524287, SEEK_SET), 0);
    CHECK_EQ(fputc(0, f), 0);
    CHECK_EQ(fclose(f), 0);
    rl_gc *m = rl_gc_create();
    CHECK(m != NULL);
    CHECK(rl_gc_mount_card(m, path));
    select_a(m, 0x100);
    send_bytes(m, 0x20000100, 4);
    rl_gc_write(m, EXI + 4, 4, 0x5000);
    rl_gc_write(m, EXI + 8, 4, 64);
    rl_gc_write(m, EXI + 12, 4, 3);
    for (unsigned i = 0; i < 12; ++i)
        CHECK_EQ(rl_gc_mem1(m)[0x5000 + 20 + i], i);
    CHECK_EQ(rl_gc_mem1(m)[0x5000 + 58], 0xbd);
    rl_gc_destroy(m);
    CHECK_EQ(remove(path), 0);
    CHECK_EQ(rmdir(dir), 0);
}

TEST(gc_exi_card_page_persists_and_sector_erase_resets_it)
{
    char dir[PATH_MAX], path[PATH_MAX + 32];
    CHECK(t_mkdtemp(dir, sizeof dir, "gc-test-card-XXXXXX"));
    snprintf(path, sizeof path, "%s/image.raw", dir);
    rl_gc *m = rl_gc_create();
    CHECK(m != NULL);
    CHECK(!(rl_gc_read(m, EXI, 4) & 0x1000));
    CHECK(rl_gc_mount_card(m, path));
    CHECK(rl_gc_read(m, EXI, 4) & 0x1000);
    select_a(m, 0x80);
    send_bytes(m, 0, 2);
    rl_gc_write(m, EXI + 12, 4, 0x31);
    CHECK_EQ(rl_gc_read(m, EXI + 16, 4), 4);
    select_a(m, 0x0a);
    select_a(m, 0x80);
    send_bytes(m, 0x81010000, 2);
    select_a(m, 0x0a);
    rl_gc_write(m, RL_GC_PI_INTMR, 4, 16);
    select_a(m, 0x84);
    send_bytes(m, 0xf2005000, 4);
    send_bytes(m, 0, 1);
    select_a(m, 0x8c);
    CHECK(!rl_gc_external(m));
    memset(rl_gc_mem1(m) + 0x5000, 0x35, 128);
    dma(m, 1);
    CHECK(rl_gc_external(m));
    select_a(m, 0x09);
    CHECK(rl_gc_external(m));
    select_a(m, 0x03);
    CHECK(!rl_gc_external(m));
    rl_gc_destroy(m);
    m = rl_gc_create();
    CHECK(rl_gc_mount_card(m, path));
    for (int pass = 0; pass < 2; pass++) {
        select_a(m, 0x80);
        send_bytes(m, 0x52005000, 4);
        send_bytes(m, 0, 1);
        send_bytes(m, 0, 4);
        dma(m, 0);
        CHECK_EQ(rl_gc_mem1(m)[0x507f], pass ? 0xff : 0x35);
        CHECK_EQ(rl_gc_mem1(m)[0x5080], 0xff);
        select_a(m, 0);
        select_a(m, 0x80);
        send_bytes(m, 0xf1005000, 3);
        select_a(m, 0);
    }
    rl_gc_destroy(m);
    CHECK_EQ(remove(path), 0);
    CHECK_EQ(rmdir(dir), 0);
}

/* The SDK's two 16-bit checksums over `len` bytes at `at`, compared with the pair stored at `at + stored` (or, for a
 * negative `stored`, the pair 4 bytes before `at`). */
static bool card_sum(const uint8_t *card, int at, int len, int stored)
{
    uint16_t c1 = 0, c2 = 0;
    for (int i = 0; i < len; i += 2) {
        uint16_t v = (uint16_t)((card[at + i] << 8) | card[at + i + 1]);
        c1 = (uint16_t)(c1 + v);
        c2 = (uint16_t)(c2 + (uint16_t)(v ^ 0xffff));
    }
    if (c1 == 0xffff) c1 = 0;
    if (c2 == 0xffff) c2 = 0;
    int o = at + stored;
    return ((card[o] << 8) | card[o + 1]) == c1 && ((card[o + 2] << 8) | card[o + 3]) == c2;
}

TEST(gc_default_card_is_a_blank_per_game_file_in_the_save_dir)
{
    char root[PATH_MAX], gcm[PATH_MAX + 32], dir[PATH_MAX + 32], file[PATH_MAX + 64];
    CHECK(t_mkdtemp(root, sizeof root, "gc-card-default-XXXXXX"));
    snprintf(gcm, sizeof gcm, "%s/card-id.gcm", root);
    snprintf(dir, sizeof dir, "%s/saves", root);
    snprintf(file, sizeof file, "%s/GZLE01.card.raw", dir);
    FILE *d = fopen(gcm, "wb");
    CHECK(d != NULL);
    CHECK_EQ(fwrite("GZLE01\0\0", 1, 8, d), 8);
    CHECK_EQ(fwrite("                        ", 1, 24, d), 24);
    fclose(d);
    rl_gc *m = rl_gc_create();
    CHECK(m != NULL);
    CHECK(!rl_gc_mount_default_card(m, dir));
    CHECK(rl_gc_mount_disc(m, gcm));
    CHECK(rl_gc_mount_default_card(m, dir));
    CHECK(rl_gc_read(m, EXI, 4) & 0x1000);
    rl_gc_destroy(m);
    FILE *f = fopen(file, "rb");
    CHECK(f != NULL);
    static uint8_t card[4 * 128 * 1024];
    CHECK_EQ(fread(card, 1, sizeof card, f), sizeof card);
    CHECK(fgetc(f) == EOF);
    fclose(f);
    /* A formatted card as the SDK's CARDCheck wants it: the header, both directories and both allocation tables
     * carry checksums, the card is 4 Mbit with every block past the system area free. */
    CHECK(card_sum(card, 0, 0x1fc, 0x1fc));
    CHECK_EQ((card[0x20] << 8) | card[0x21], 0);
    CHECK_EQ((card[0x22] << 8) | card[0x23], 4);
    for (int blk = 1; blk <= 2; blk++)
        CHECK(card_sum(card, blk * 0x2000, 0x1ffc, 0x1ffc));
    for (int blk = 3; blk <= 4; blk++) {
        CHECK(card_sum(card, blk * 0x2000 + 4, 0x1ffc, -4));
        CHECK_EQ((card[blk * 0x2000 + 6] << 8) | card[blk * 0x2000 + 7], 59);
        CHECK_EQ((card[blk * 0x2000 + 8] << 8) | card[blk * 0x2000 + 9], 4);
    }
    CHECK_EQ(card[0x2000], 0xff);
    CHECK_EQ(remove(file), 0);
    CHECK_EQ(remove(dir), 0);
    CHECK_EQ(remove(gcm), 0);
    CHECK_EQ(rmdir(root), 0);
}

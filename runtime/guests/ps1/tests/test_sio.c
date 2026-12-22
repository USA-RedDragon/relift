/**
 * @file test_sio.c
 * @brief SIO0, the pad and the memory card: the byte exchange at BR 88h
 * (8 bits of 88h cycles), SR bits, the /ACK timing, IRQ7, the 8-byte RX
 * FIFO, a pad read, a card read and write with the FLAG byte, a bad
 * checksum, a bad sector, and no card inserted. Expected values are
 * psx-spx's tables; the /ACK delays are the oracle's (see sio.c).
 */
#include "runner.h"

#include "cards.h"
#include "ps1.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(_WIN32)
#include <process.h>
#define getpid _getpid
#else
#include <unistd.h>
#endif

#define DATA 0x1F801040u
#define STAT 0x1F801044u
#define CTRL 0x1F80104Au
#define BAUD 0x1F80104Eu

enum { BYTE = 8 * 0x88 };

static uint64_t g_now;

static rl_ps1 *machine(void)
{
    rl_ps1 *m = rl_ps1_create();
    if (m) {
        g_now = 0;
        rl_ps1_set_now(m, 0);
        rl_ps1_write(m, 0x1F801048u, 2, 0x000D);
        rl_ps1_write(m, BAUD, 2, 0x0088);
    }
    return m;
}

static void tick(rl_ps1 *m, uint64_t n)
{
    g_now += n;
    rl_ps1_set_now(m, g_now);
}

static uint32_t rd(rl_ps1 *m, uint32_t a, uint32_t size)
{
    uint32_t v = 0;
    rl_ps1_read(m, a, size, &v);
    return v;
}

/** @brief Sends b with /CS on port, waits for the byte and its /ACK (if any) and returns the byte received; *acked tells whether /ACK came. */
static uint8_t xfer(rl_ps1 *m, uint8_t b, bool *acked)
{
    rl_ps1_write(m, DATA, 1, b);
    tick(m, BYTE);
    uint8_t in = (uint8_t)rd(m, DATA, 1);
    bool a = false;
    for (uint32_t i = 0; i < 40000 && !a; i += 16) {
        tick(m, 16);
        a = (rd(m, STAT, 4) & 0x80u) != 0;
    }
    if (a)
        tick(m, 200);
    if (acked)
        *acked = a;
    return in;
}

TEST(card_format_inserted_preserves_frames_36_through_1023)
{
    rl_ps1 *m = machine();
    CHECK(m);
    uint8_t data[RL_PS1_CARD_SIZE];
    memset(data, 0x55, sizeof data);
    rl_ps1_set_card(m, 0, data);
    CHECK(rl_ps1_card_format_inserted(m, 0));
    CHECK_EQ(data[0], 'M');
    CHECK_EQ(data[1], 'C');
    CHECK_EQ(data[128], 0xA0u);
    CHECK_EQ(data[35u * 128], 0xFFu);
    for (size_t i = 36u * 128; i < sizeof data; i++)
        CHECK_EQ(data[i], 0x55u);
    CHECK_EQ(rl_ps1_card_writes(m, 0), 1u);
    rl_ps1_destroy(m);
}

static void select_port(rl_ps1 *m, uint32_t port) { rl_ps1_write(m, CTRL, 2, 0x1003u | (port ? 0x2000u : 0u)); }

/** @brief A byte takes 8 * BR cycles: TX idle (SR bit 2) clears at the write and sets after it; RX not empty sets then. */
TEST(sio_byte_takes_eight_bit_times)
{
    rl_ps1 *m = machine();
    CHECK(m != NULL);
    CHECK_EQ(rd(m, STAT, 4) & 7u, 5u);
    select_port(m, 0);
    rl_ps1_write(m, DATA, 1, 0x01);
    CHECK_EQ(rd(m, STAT, 4) & 7u, 1u);
    tick(m, BYTE - 1);
    CHECK_EQ(rd(m, STAT, 4) & 7u, 1u);
    tick(m, 1);
    CHECK_EQ(rd(m, STAT, 4) & 7u, 7u);
    CHECK_EQ(rd(m, DATA, 1), 0xFFu);
    rl_ps1_destroy(m);
}

/** @brief A pad's /ACK comes 40h cycles after the byte, holds 100 cycles, and raises IRQ7 with CR bit 12; CR bit 4 acknowledges. */
TEST(sio_pad_ack_timing_and_irq)
{
    rl_ps1 *m = machine();
    CHECK(m != NULL);
    rl_ps1_set_pad(m, 0, true, 0);
    select_port(m, 0);
    rl_ps1_write(m, DATA, 1, 0x01);
    tick(m, BYTE + 0x3F);
    CHECK_EQ(rd(m, STAT, 4) & 0x280u, 0u);
    tick(m, 1);
    CHECK_EQ(rd(m, STAT, 4) & 0x280u, 0x280u);
    CHECK(rl_ps1_irq_stat(m) & RL_PS1_IRQ_PAD);
    tick(m, 99);
    CHECK_EQ(rd(m, STAT, 4) & 0x80u, 0x80u);
    tick(m, 1);
    CHECK_EQ(rd(m, STAT, 4) & 0x80u, 0u);
    rl_ps1_write(m, CTRL, 2, 0x1013);
    CHECK_EQ(rd(m, STAT, 4) & 0x200u, 0u);
    rl_ps1_destroy(m);
}

/** @brief psx-spx Communication Sequence: 01 42 00 00 00 gets FF 41 5A and the buttons (0 = pressed), with no /ACK after the last byte. */
TEST(sio_pad_read_buttons)
{
    rl_ps1 *m = machine();
    CHECK(m != NULL);
    rl_ps1_set_pad(m, 0, true, 0x4008);
    select_port(m, 0);
    static const uint8_t send[5] = {0x01, 0x42, 0x00, 0x00, 0x00};
    static const uint8_t want[5] = {0xFF, 0x41, 0x5A, 0xF7, 0xBF};
    static const bool ack[5] = {true, true, true, true, false};
    for (int i = 0; i < 5; i++) {
        bool a;
        CHECK_EQ(xfer(m, send[i], &a), want[i]);
        CHECK_EQ(a, ack[i]);
    }
    rl_ps1_destroy(m);
}

/** @brief With nothing on the port, the address byte reads FFh and no /ACK comes. */
TEST(sio_empty_port_reads_ff_without_ack)
{
    rl_ps1 *m = machine();
    CHECK(m != NULL);
    select_port(m, 1);
    bool a;
    CHECK_EQ(xfer(m, 0x01, &a), 0xFFu);
    CHECK(!a);
    CHECK_EQ(xfer(m, 0x81, &a), 0xFFu);
    CHECK(!a);
    rl_ps1_destroy(m);
}

/** @brief psx-spx: the RX FIFO holds 8 bytes; a 32-bit DR read gives the next four and removes four; an empty FIFO reads back what is left in it. */
TEST(sio_rx_fifo_eight_bytes)
{
    rl_ps1 *m = machine();
    CHECK(m != NULL);
    rl_ps1_set_pad(m, 0, true, 0);
    select_port(m, 0);
    static const uint8_t send[5] = {0x01, 0x42, 0x00, 0x00, 0x00};
    for (int i = 0; i < 5; i++) {
        rl_ps1_write(m, DATA, 1, send[i]);
        tick(m, BYTE + 0x40 + 100);
    }
    CHECK_EQ(rd(m, DATA, 4), 0xFF5A41FFu);
    CHECK_EQ(rd(m, STAT, 4) & 2u, 2u);
    CHECK_EQ(rd(m, DATA, 1), 0xFFu);
    CHECK_EQ(rd(m, STAT, 4) & 2u, 0u);
    rl_ps1_destroy(m);
}

static void card_cmd(rl_ps1 *m, const uint8_t *send, uint8_t *got, bool *acks, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++)
        got[i] = xfer(m, send[i], &acks[i]);
}

/** @brief psx-spx Read: FLAG 08h, 5A 5D, confirmed address, 128 data bytes, checksum, 47h; the /ACK after the 7th byte is about 31000 cycles late. */
TEST(sio_card_read_sector)
{
    rl_ps1 *m = machine();
    CHECK(m != NULL);
    uint8_t *card = calloc(1, RL_PS1_CARD_SIZE);
    CHECK(card != NULL);
    for (uint32_t i = 0; i < 128; i++)
        card[0x12 * 128 + i] = (uint8_t)(i * 3);
    rl_ps1_set_card(m, 0, card);
    select_port(m, 0);
    uint8_t send[140] = {0x81, 'R', 0, 0, 0x00, 0x12};
    uint8_t got[140];
    bool acks[140];
    for (int i = 0; i < 6; i++) {
        bool a;
        got[i] = xfer(m, send[i], &a);
        acks[i] = a;
    }
    rl_ps1_write(m, DATA, 1, 0);
    tick(m, BYTE);
    got[6] = (uint8_t)rd(m, DATA, 1);
    tick(m, 0x100 + 30000);
    CHECK_EQ(rd(m, STAT, 4) & 0x80u, 0u);
    tick(m, 1000);
    CHECK_EQ(rd(m, STAT, 4) & 0x80u, 0x80u);
    tick(m, 200);
    card_cmd(m, send + 7, got + 7, acks + 7, 133);
    static const uint8_t head[10] = {0xFF, 0x08, 0x5A, 0x5D, 0x00, 0x00, 0x5C, 0x5D, 0x00, 0x12};
    for (int i = 0; i < 10; i++)
        CHECK_EQ(got[i], head[i]);
    uint8_t x = 0x12;
    for (uint32_t i = 0; i < 128; i++) {
        CHECK_EQ(got[10 + i], (uint8_t)(i * 3));
        x ^= (uint8_t)(i * 3);
    }
    CHECK_EQ(got[138], x);
    CHECK_EQ(got[139], 0x47u);
    CHECK(!acks[139]);
    rl_ps1_destroy(m);
    free(card);
}

/** @brief psx-spx Write: the card echoes, ends 5C 5D 47h, keeps the data and clears FLAG bit 3; a bad checksum ends 4Eh and a bad sector FFh, neither writing. */
TEST(sio_card_write_sector)
{
    rl_ps1 *m = machine();
    CHECK(m != NULL);
    uint8_t *card = calloc(1, RL_PS1_CARD_SIZE);
    CHECK(card != NULL);
    rl_ps1_set_card(m, 0, card);
    for (int pass = 0; pass < 3; pass++) {
        select_port(m, 0);
        uint8_t send[138] = {0x81, 'W', 0, 0, (uint8_t)(pass == 2 ? 0x04 : 0x00), 0x3F};
        uint8_t x = send[4] ^ send[5];
        for (uint32_t i = 0; i < 128; i++) {
            send[6 + i] = (uint8_t)(0xA0 + i + pass);
            x ^= send[6 + i];
        }
        send[134] = (uint8_t)(pass == 1 ? x ^ 1 : x);
        uint8_t got[138];
        bool acks[138];
        card_cmd(m, send, got, acks, 138);
        CHECK_EQ(got[1], pass == 0 ? 0x08u : 0x00u);
        CHECK_EQ(got[135], 0x5Cu);
        CHECK_EQ(got[136], 0x5Du);
        CHECK_EQ(got[137], pass == 0 ? 0x47u : pass == 1 ? 0x4Eu : 0xFFu);
        rl_ps1_write(m, CTRL, 2, 0);
    }
    for (uint32_t i = 0; i < 128; i++)
        CHECK_EQ(card[0x3F * 128 + i], (uint8_t)(0xA0 + i));
    CHECK_EQ(rl_ps1_card_writes(m, 0), 1u);
    rl_ps1_destroy(m);
    free(card);
}

/** @brief A formatted card: frame 0 "MC" with checksum 0Eh, directory frames A0h, no broken sectors (psx-spx Memory Card Data Format). */
TEST(sio_card_format)
{
    uint8_t *card = calloc(1, RL_PS1_CARD_SIZE);
    CHECK(card != NULL);
    rl_ps1_card_format(card);
    CHECK_EQ(card[0], 'M');
    CHECK_EQ(card[1], 'C');
    CHECK_EQ(card[0x7F], 0x0Eu);
    CHECK_EQ(card[0x80], 0xA0u);
    CHECK_EQ(card[0xFF], 0xA0u);
    CHECK_EQ(card[16 * 128], 0xFFu);
    CHECK_EQ(card[40 * 128], 0u);
    CHECK_EQ(card[62 * 128 + 0x7F], 0u);
    CHECK_EQ(card[63 * 128 + 0x7F], 0x0Eu);
    free(card);
}

static uint8_t write_sector_status(rl_ps1 *m, unsigned port, uint8_t value)
{
    uint8_t send[138] = {0x81, 'W', 0, 0, 0, 0x3F};
    memset(send + 6, value, 128);
    send[134] = 0x3F;
    uint8_t got[138];
    bool acks[138];
    select_port(m, port);
    card_cmd(m, send, got, acks, 138);
    rl_ps1_write(m, CTRL, 2, 0);
    return got[137];
}

static void write_sector(rl_ps1 *m, unsigned port, uint8_t value)
{
    CHECK_EQ(write_sector_status(m, port, value), 0x47u);
}

static void read_sector(rl_ps1 *m, unsigned port, uint8_t value)
{
    uint8_t send[140] = {0x81, 'R', 0, 0, 0, 0x3F}, got[140];
    bool acks[140];
    select_port(m, port);
    card_cmd(m, send, got, acks, 140);
    CHECK_EQ(got[139], 0x47u);
    for (size_t i = 10; i < 138; i++)
        CHECK_EQ(got[i], value);
    rl_ps1_write(m, CTRL, 2, 0);
}

enum card_alias { SAME_TEXT, DOT_PREFIX, SYMLINK, HARD_LINK, MISSING };

static void check_card_alias(enum card_alias alias)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "ps1-cards.XXXXXX"));
    const char *slot1 = "card.mcd";
    const char *slot2 = slot1;
    uint8_t *image = calloc(1, RL_PS1_CARD_SIZE);
    CHECK(image != NULL);
    rl_ps1_card_format(image);
    if (alias != MISSING) {
        int fd = openat(dir.fd, slot1, O_WRONLY | O_CREAT | O_EXCL, 0600);
        CHECK(fd >= 0);
        CHECK_EQ(write(fd, image, RL_PS1_CARD_SIZE), RL_PS1_CARD_SIZE);
        CHECK_EQ(close(fd), 0);
    }
    free(image);
    switch (alias) {
    case SAME_TEXT: break;
    case DOT_PREFIX: slot2 = "./card.mcd"; break;
    case SYMLINK:
        slot2 = "symlink.mcd";
        CHECK_EQ(symlinkat(slot1, dir.fd, slot2), 0);
        break;
    case HARD_LINK:
        slot2 = "hardlink.mcd";
        CHECK_EQ(linkat(dir.fd, slot1, dir.fd, slot2, 0), 0);
        break;
    case MISSING:
        CHECK_EQ(mkdirat(dir.fd, "sub", 0700), 0);
        CHECK_EQ(symlinkat("sub", dir.fd, "linked-dir"), 0);
        slot1 = "sub/new.mcd";
        slot2 = "./linked-dir/new.mcd";
        break;
    }
    rl_ps1 *m = machine();
    CHECK(m != NULL);
    int cwd = open(".", O_RDONLY | O_DIRECTORY);
    CHECK(cwd >= 0);
    CHECK_EQ(fchdir(dir.fd), 0);
    rl_ps1_cards *cards = rl_ps1_cards_open(m, slot1, slot2);
    int restored = fchdir(cwd);
    close(cwd);
    bool rejected = cards == NULL;
    rl_ps1_cards_close(cards);
    rl_ps1_destroy(m);
    CHECK_EQ(restored, 0);
    CHECK(rejected);
}

TEST(sio_persistent_card_rejects_identical_paths) { check_card_alias(SAME_TEXT); }
TEST(sio_persistent_card_rejects_dot_prefix) { check_card_alias(DOT_PREFIX); }
TEST(sio_persistent_card_rejects_symlink) { check_card_alias(SYMLINK); }
TEST(sio_persistent_card_rejects_hard_link) { check_card_alias(HARD_LINK); }
TEST(sio_persistent_card_rejects_missing_file_alias) { check_card_alias(MISSING); }

TEST(sio_first_card_save_preserves_a_file_created_after_mount)
{
    T_SCOPED_DIR(dir);
    char path[4096];
    CHECK(t_scoped_dir_make(&dir, "ps1-card-race-XXXXXX"));
    int len = snprintf(path, sizeof path, "%s/card.mcr", dir.path);
    CHECK(len > 0 && (size_t)len < sizeof path);
    rl_ps1 *m = machine();
    CHECK(m != NULL);
    rl_ps1_cards *cards = rl_ps1_cards_open(m, path, NULL);
    CHECK(cards != NULL);
    write_sector(m, 0, 0x17);
    const char sentinel[] = "another process created this";
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    CHECK_EQ(fwrite(sentinel, 1, sizeof sentinel, f), sizeof sentinel);
    CHECK_EQ(fclose(f), 0);
    bool saved = rl_ps1_cards_flush(cards);
    rl_ps1_cards_close(cards);
    rl_ps1_destroy(m);
    CHECK(!saved);
    f = fopen(path, "rb");
    CHECK(f != NULL);
    char seen[sizeof sentinel];
    CHECK_EQ(fread(seen, 1, sizeof seen, f), sizeof seen);
    CHECK_EQ(fgetc(f), EOF);
    CHECK_EQ(fclose(f), 0);
    CHECK(!memcmp(seen, sentinel, sizeof seen));
}

TEST(sio_persistent_cards_refuse_a_late_directory_alias)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "ps1-cards.XXXXXX"));
    CHECK_EQ(mkdirat(dir.fd, "live", 0700), 0);
    CHECK_EQ(mkdirat(dir.fd, "later", 0700), 0);
    char live[PATH_MAX], later[PATH_MAX];
    int n = snprintf(live, sizeof live, "%s/live/card.mcd", dir.path);
    CHECK(n > 0 && (size_t)n < sizeof live);
    n = snprintf(later, sizeof later, "%s/later/card.mcd", dir.path);
    CHECK(n > 0 && (size_t)n < sizeof later);
    rl_ps1 *m = machine();
    CHECK(m != NULL);
    rl_ps1_cards *cards = rl_ps1_cards_open(m, live, later);
    CHECK(cards != NULL);
    write_sector(m, 0, 0x17);
    write_sector(m, 1, 0x6C);
    CHECK(rl_ps1_cards_flush(cards));

    write_sector(m, 1, 0xD4);
    CHECK_EQ(renameat(dir.fd, "later", dir.fd, "held"), 0);
    CHECK_EQ(symlinkat("live", dir.fd, "later"), 0);
    CHECK(!rl_ps1_cards_flush(cards));
    FILE *saved = fopen(live, "rb");
    CHECK(saved != NULL);
    CHECK_EQ(fseek(saved, 0x3F * 128, SEEK_SET), 0);
    int on_disk = fgetc(saved);
    CHECK_EQ(fclose(saved), 0);
    CHECK_EQ(on_disk, 0x17);

    CHECK_EQ(unlinkat(dir.fd, "later", 0), 0);
    CHECK_EQ(renameat(dir.fd, "held", dir.fd, "later"), 0);
    CHECK(rl_ps1_cards_flush(cards));
    rl_ps1_cards_close(cards);
    cards = rl_ps1_cards_open(m, live, later);
    CHECK(cards != NULL);
    read_sector(m, 0, 0x17);
    read_sector(m, 1, 0xD4);
    rl_ps1_cards_close(cards);
    rl_ps1_destroy(m);
}

TEST(sio_persistent_cards_save_under_separate_missing_parents)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "ps1-cards.XXXXXX"));
    char paths[2][PATH_MAX];
    for (unsigned i = 0; i < 2; i++) {
        int n = snprintf(paths[i], sizeof paths[i], "%s/new%u/nested/card.mcd", dir.path, i);
        CHECK(n > 0 && (size_t)n < sizeof paths[i]);
    }
    rl_ps1 *m = machine();
    CHECK(m != NULL);
    rl_ps1_cards *cards = rl_ps1_cards_open(m, paths[0], paths[1]);
    CHECK(cards != NULL);
    CHECK(rl_ps1_cards_flush(cards));
    CHECK(faccessat(dir.fd, "new0", F_OK, 0) < 0);
    CHECK(faccessat(dir.fd, "new1", F_OK, 0) < 0);
    write_sector(m, 0, 0x17);
    write_sector(m, 1, 0xD4);
    CHECK(rl_ps1_cards_flush(cards));
    rl_ps1_cards_close(cards);
    cards = rl_ps1_cards_open(m, paths[0], paths[1]);
    CHECK(cards != NULL);
    read_sector(m, 0, 0x17);
    read_sector(m, 1, 0xD4);
    rl_ps1_cards_close(cards);
    rl_ps1_destroy(m);
}

static void check_stale_card_write(bool replace)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "ps1-cards.XXXXXX"));
    char path[PATH_MAX];
    int n = snprintf(path, sizeof path, "%s/card.mcd", dir.path);
    CHECK(n > 0 && (size_t)n < sizeof path);
    rl_ps1 *m = machine();
    CHECK(m != NULL);
    rl_ps1_cards *cards = rl_ps1_cards_open(m, path, NULL);
    CHECK(cards != NULL);
    write_sector(m, 0, 0x17);
    CHECK(rl_ps1_cards_flush(cards));
    if (replace) {
        int fd = openat(dir.fd, "replacement", O_WRONLY | O_CREAT | O_EXCL, 0600);
        CHECK(fd >= 0);
        CHECK_EQ(write(fd, "new", 3), 3);
        CHECK_EQ(close(fd), 0);
        CHECK_EQ(renameat(dir.fd, "replacement", dir.fd, "card.mcd"), 0);
    } else {
        CHECK_EQ(unlinkat(dir.fd, "card.mcd", 0), 0);
    }
    uint8_t status = write_sector_status(m, 0, 0xD4);
    uint8_t sector[128] = {0};
    bool raw = rl_ps1_card_write_sector(m, 0, 0x3F, sector);
    bool bytes = rl_ps1_card_write_bytes(m, 0, 0x3F * 128, sector, sizeof sector);
    bool formatted = rl_ps1_card_format_inserted(m, 0);
    read_sector(m, 0, 0x17);
    rl_ps1_cards_close(cards);
    rl_ps1_destroy(m);
    CHECK_EQ(status, 0xFFu);
    CHECK(!raw && !bytes && !formatted);
    if (replace) {
        FILE *f = fopen(path, "rb");
        CHECK(f != NULL);
        char content[4] = {0};
        CHECK_EQ(fread(content, 1, sizeof content, f), 3u);
        CHECK_EQ(fclose(f), 0);
        CHECK(!strcmp(content, "new"));
    } else {
        CHECK(faccessat(dir.fd, "card.mcd", F_OK, 0) < 0);
    }
}

TEST(sio_persistent_cards_reject_writes_after_replacement) { check_stale_card_write(true); }
TEST(sio_persistent_cards_reject_writes_after_deletion) { check_stale_card_write(false); }

TEST(sio_persistent_cards_save_the_unaffected_slot_when_another_image_appears)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "ps1-slots-XXXXXX"));
    char a[PATH_MAX], b[PATH_MAX];
    int n = snprintf(a, sizeof a, "%s/first.mcr", dir.path);
    CHECK(n > 0 && (size_t)n < sizeof a);
    n = snprintf(b, sizeof b, "%s/second.mcr", dir.path);
    CHECK(n > 0 && (size_t)n < sizeof b);
    rl_ps1 *m = machine();
    CHECK(m);
    rl_ps1_cards *cards = rl_ps1_cards_open(m, a, b);
    CHECK(cards);
    write_sector(m, 0, 0x17);
    write_sector(m, 1, 0x33);
    FILE *other = fopen(b, "wbx");
    CHECK(other);
    CHECK_EQ(fputc(0x55, other), 0x55);
    CHECK_EQ(fclose(other), 0);
    CHECK(!rl_ps1_cards_flush(cards));
    CHECK_EQ(access(a, F_OK), 0);
    CHECK_EQ(unlink(b), 0);
    CHECK(rl_ps1_cards_flush(cards));
    rl_ps1_cards_close(cards);
    cards = rl_ps1_cards_open(m, a, b);
    CHECK(cards);
    read_sector(m, 0, 0x17);
    read_sector(m, 1, 0x33);
    rl_ps1_cards_close(cards);
    rl_ps1_destroy(m);
}

TEST(sio_persistent_cards_keep_permissions_and_refuse_a_stale_second_writer)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "ps1-writers-XXXXXX"));
    char path[PATH_MAX];
    int n = snprintf(path, sizeof path, "%s/card.mcr", dir.path);
    CHECK(n > 0 && (size_t)n < sizeof path);
    rl_ps1 *m = machine();
    CHECK(m);
    rl_ps1_cards *cards = rl_ps1_cards_open(m, path, NULL);
    CHECK(cards);
    write_sector(m, 0, 0x17);
    CHECK(rl_ps1_cards_flush(cards));
    CHECK_EQ(chmod(path, 0600), 0);
    rl_ps1 *second = rl_ps1_create();
    CHECK(second);
    rl_ps1_cards *stale = rl_ps1_cards_open(second, path, NULL);
    CHECK(stale);
    uint8_t data[128] = {0xFF};
    CHECK(rl_ps1_card_write_sector(second, 0, 0x3F, data));
    write_sector(m, 0, 0x33);
    mode_t previous = umask(0022);
    bool saved = rl_ps1_cards_flush(cards);
    umask(previous);
    CHECK(saved);
    CHECK(!rl_ps1_cards_flush(stale));
    rl_ps1_cards_close(stale);
    rl_ps1_destroy(second);
    rl_ps1_cards_close(cards);
    cards = rl_ps1_cards_open(m, path, NULL);
    CHECK(cards);
    read_sector(m, 0, 0x33);
    rl_ps1_cards_close(cards);
    rl_ps1_destroy(m);
    struct stat info;
    CHECK_EQ(stat(path, &info), 0);
    CHECK_EQ(info.st_mode & 0777, 0600);
}

TEST(sio_persistent_cards_keep_both_slots_separate_and_do_not_write_clean_images)
{
    const char *dir = getenv("TMPDIR");
    char paths[2][512];
    for (unsigned i = 0; i < 2; i++) {
        snprintf(paths[i], sizeof paths[i], "%s/relift-ps1-card-%ld-%u.mcr", dir && *dir ? dir : ".", (long)getpid(), i);
        remove(paths[i]);
    }
    rl_ps1 *m = machine();
    CHECK(m != NULL);
    rl_ps1_cards *cards = rl_ps1_cards_open(m, paths[0], paths[1]);
    CHECK(cards != NULL);
    CHECK(rl_ps1_cards_flush(cards));
    CHECK(fopen(paths[0], "rb") == NULL);
    CHECK(fopen(paths[1], "rb") == NULL);
    write_sector(m, 0, 0x17);
    CHECK(rl_ps1_cards_flush(cards));
    CHECK(fopen(paths[1], "rb") == NULL);
    write_sector(m, 1, 0xD4);
    CHECK(rl_ps1_cards_flush(cards));
    rl_ps1_cards_close(cards);
    rl_ps1_destroy(m);

    m = machine();
    CHECK(m != NULL);
    cards = rl_ps1_cards_open(m, paths[0], paths[1]);
    CHECK(cards != NULL);
    read_sector(m, 0, 0x17);
    read_sector(m, 1, 0xD4);
    rl_ps1_cards_close(cards);
    rl_ps1_destroy(m);
    for (unsigned i = 0; i < 2; i++)
        CHECK_EQ(remove(paths[i]), 0);
}

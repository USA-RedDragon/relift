/** @file test_slot1_save.c
 * @brief Raw save images supplied by an optional Slot-1 device.
 */
#include "ndst.h"
#include "nds_int.h"
#include "core.h"

#include <string.h>
#include <unistd.h>

static void select_device(void *opaque, bool asserted, uint64_t tick)
{
    (void)opaque;
    (void)asserted;
    (void)tick;
}

static uint8_t transfer(void *opaque, uint8_t tx, uint64_t tick)
{
    (void)opaque;
    (void)tx;
    (void)tick;
    return 0xff;
}

static void install(rl_nds *m, uint8_t *data, size_t size)
{
    const rl_nds_slot1_device device = {
        .select = select_device, .transfer = transfer, .save_data = data, .save_size = size,
    };
    CHECK_EQ(rl_nds_slot1_install(m, &device), 0);
}

TEST(slot1_round_trips_an_image_larger_than_the_stock_cap)
{
    rl_nds *m = ndst_new()->m;
    static uint8_t backing[NDS_BACKUP_MAX + 37];
    static uint8_t image[sizeof backing];
    memset(image, 0x76, sizeof image);
    image[sizeof image - 1] = 0xaa;
    install(m, backing, sizeof backing);

    CHECK_EQ(rl_nds_save_len(m), sizeof backing);
    CHECK(rl_nds_save_data(m) == backing);
    CHECK_EQ(rl_nds_save_load(m, image, sizeof image), 0);
    CHECK_EQ(memcmp(backing, image, sizeof image), 0);

    char path[4096];
    int fd = t_mkstemp(path, sizeof path, "nds_slot1_save_XXXXXX");
    CHECK(fd >= 0);
    CHECK_EQ(close(fd), 0);
    CHECK_EQ(rl_nds_save_write(m, path), 0);
    memset(backing, 0, sizeof backing);
    rl_nds_slot1_dirty(m, 0);
    CHECK_EQ(rl_nds_save_read(m, path), 0);
    CHECK_EQ(unlink(path), 0);
    CHECK_EQ(memcmp(backing, image, sizeof image), 0);
    CHECK(!rl_nds_save_dirty(m));
}

TEST(slot1_poll_waits_for_quiet_after_the_last_write_even_after_reset)
{
    ndst *t = ndst_new();
    static uint8_t backing[] = {0xc1, 0xc2, 0xc3};
    install(t->m, backing, sizeof backing);
    char path[4096];
    int fd = t_mkstemp(path, sizeof path, "nds_slot1_poll_XXXXXX");
    CHECK(fd >= 0);
    CHECK_EQ(close(fd), 0);
    CHECK_EQ(unlink(path), 0);

    ndst_both(t, 10);
    rl_nds_slot1_dirty(t->m, 10);
    ndst_both(t, 16);
    backing[1] = 0xe2;
    rl_nds_slot1_dirty(t->m, 16);
    CHECK(rl_nds_save_dirty(t->m));
    nds_cart_reset(t->m);
    CHECK(rl_nds_save_data(t->m) == backing);
    CHECK_EQ(backing[1], 0xe2);
    CHECK(rl_nds_save_dirty(t->m));

    ndst_both(t, 24);
    CHECK_EQ(rl_nds_save_poll(t->m, path, 10), 0);
    CHECK_EQ(rl_nds_save_read(t->m, path), 1);
    ndst_both(t, 26);
    CHECK_EQ(rl_nds_save_poll(t->m, path, 10), 1);
    CHECK(!rl_nds_save_dirty(t->m));
    CHECK_EQ(rl_nds_save_poll(t->m, path, 10), 0);
    memset(backing, 0, sizeof backing);
    CHECK_EQ(rl_nds_save_read(t->m, path), 0);
    CHECK_EQ(unlink(path), 0);
    CHECK_EQ(memcmp(backing, "\xc1\xe2\xc3", sizeof backing), 0);
}

TEST(slot1_rejects_wrong_length_without_changing_the_image)
{
    rl_nds *m = ndst_new()->m;
    static uint8_t backing[] = {1, 2, 3};
    const uint8_t invalid[] = {4, 5, 6, 7};
    install(m, backing, sizeof backing);
    rl_nds_slot1_dirty(m, 0);
    CHECK_EQ(rl_nds_save_load(m, NULL, sizeof backing), -1);

    char path[4096];
    int fd = t_mkstemp(path, sizeof path, "nds_slot1_length_XXXXXX");
    CHECK(fd >= 0);
    CHECK_EQ(close(fd), 0);
    const size_t lengths[] = {0, sizeof backing - 1, sizeof backing + 1};
    for (size_t i = 0; i < sizeof lengths / sizeof lengths[0]; i++) {
        CHECK_EQ(rl_nds_save_load(m, invalid, lengths[i]), -1);
        CHECK_EQ(memcmp(backing, "\x01\x02\x03", sizeof backing), 0);
        CHECK(rl_nds_save_dirty(m));

        CHECK(rl_file_save_complete(rl_file_save_write(path, invalid, lengths[i])));
        CHECK_EQ(rl_nds_save_read(m, path), -1);
        CHECK_EQ(memcmp(backing, "\x01\x02\x03", sizeof backing), 0);
        CHECK(rl_nds_save_dirty(m));
    }
    CHECK_EQ(unlink(path), 0);
}

TEST(slot1_failed_write_keeps_the_image_dirty)
{
    rl_nds *m = ndst_new()->m;
    static uint8_t backing[] = {1};
    install(m, backing, sizeof backing);
    rl_nds_slot1_dirty(m, 0);

    char dir[4096];
    CHECK(t_mkdtemp(dir, sizeof dir, "nds_slot1_write_XXXXXX"));
    CHECK_EQ(rl_nds_save_write(m, dir), -1);
    CHECK(rl_nds_save_dirty(m));
    CHECK_EQ(rmdir(dir), 0);
}

TEST(slot1_without_a_device_keeps_stock_save_behavior)
{
    rl_nds *m = ndst_new()->m;
    CHECK_EQ(rl_nds_save_len(m), 0);
    CHECK(rl_nds_save_data(m) == NULL);
    rl_nds_slot1_dirty(m, 0);
    CHECK(!rl_nds_save_dirty(m));

    char path[4096];
    int fd = t_mkstemp(path, sizeof path, "nds_stock_save_XXXXXX");
    CHECK(fd >= 0);
    CHECK_EQ(close(fd), 0);
    CHECK_EQ(rl_nds_save_write(m, path), 1);

    uint8_t image[512];
    memset(image, 0x57, sizeof image);
    CHECK(rl_file_save_complete(rl_file_save_write(path, image, sizeof image)));
    CHECK_EQ(rl_nds_save_read(m, path), 0);
    CHECK_EQ(m->cart.bk.kind, NDS_BK_EEPROM);
    CHECK_EQ(rl_nds_save_len(m), sizeof image);
    CHECK_EQ(memcmp(rl_nds_save_data(m), image, sizeof image), 0);
    CHECK(!rl_nds_save_dirty(m));
    CHECK_EQ(rl_nds_save_write(m, path), 0);
    CHECK_EQ(unlink(path), 0);
}

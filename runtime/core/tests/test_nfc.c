#include "nfc.h"
#include "runner.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

TEST(nfc_load_accepts_only_an_exact_synthetic_fixture)
{
    char dir[512], path[544];
    CHECK(t_mkdtemp(dir, sizeof dir, "rl_nfc_XXXXXX"));
    CHECK(snprintf(path, sizeof path, "%s/tag.rlnfc", dir) < (int)sizeof path);
    uint8_t bytes[55] = { 'R', 'L', 'N', 'F', 'C', '0', '1', 0, 1, 2, 3, 4, 5, 6, 7,
                          8, 9, 10, 11, 12, 13, 14, 'F', 'i', 'x', 0 };
    const size_t lengths[] = { 53, 54, 55, 54, 54 };
    for (size_t i = 0; i < sizeof lengths / sizeof *lengths; i++) {
        if (i == 3)
            bytes[0] = 0;
        if (i == 4) {
            bytes[0] = 'R';
            memset(bytes + 22, 'X', 32);
        }
        FILE *fp = fopen(path, "wb");
        CHECK(fp);
        CHECK_EQ(fwrite(bytes, 1, lengths[i], fp), lengths[i]);
        CHECK_EQ(fclose(fp), 0);
        rl_nfc_tag tag = { 0 };
        CHECK_EQ(rl_nfc_load(path, &tag), i == 1);
        if (i == 1) {
            CHECK_EQ(memcmp(tag.uid, bytes + 8, 7), 0);
            CHECK_EQ(memcmp(tag.model, bytes + 15, 7), 0);
            CHECK_EQ(strcmp(tag.name, "Fix"), 0);
        }
    }
    CHECK_EQ(unlink(path), 0);
    CHECK_EQ(rmdir(dir), 0);
}

TEST(nfc_area_round_trips_plain_data_per_synthetic_uid)
{
    char dir[512], path[560];
    CHECK(t_mkdtemp(dir, sizeof dir, "rl_nfc_area_XXXXXX"));
    const uint8_t uid[7] = { 1, 2, 3, 4, 5, 6, 7 }, other[7] = { 1, 2, 3, 4, 5, 6, 8 };
    const uint8_t data[RL_NFC_AREA_SIZE] = { [0] = 0x44, [RL_NFC_AREA_SIZE - 1] = 0x99 };
    uint8_t out[RL_NFC_AREA_SIZE] = { 0 };
    uint32_t id = 0;
    CHECK(!rl_nfc_area_load(dir, uid, &id, out));
    CHECK(rl_nfc_area_save(dir, uid, 0x11223344, data));
    CHECK(!rl_nfc_area_load(dir, other, &id, out));
    CHECK(rl_nfc_area_load(dir, uid, &id, out));
    CHECK_EQ(id, 0x11223344);
    CHECK_EQ(memcmp(out, data, sizeof out), 0);
    CHECK(snprintf(path, sizeof path, "%s/nfc-01020304050607.area", dir) < (int)sizeof path);
    CHECK_EQ(unlink(path), 0);
    CHECK_EQ(rmdir(dir), 0);
}

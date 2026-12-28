/** @file test_hid_spvr.c
 * @brief Shared USER and SPVR HID commands via srv:.
 */
#include "ctr_client.h"
#include "srv_hid.h"

TEST(hid_supervisor_uses_the_user_command_handler)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t h = service(c, "hid:SPVR");
    CHECK(h);
    uint32_t u = service(c, "hid:USER");
    CHECK(u);
    uint32_t coeff = call(c, u, (uint32_t[]){0x150000});
    CHECK_EQ(call(c, h, (uint32_t[]){0x150000}), coeff);
    CHECK_EQ(call(c, h, (uint32_t[]){0x170000}), 0x3f);
    ctr_hid_set_clock(false);
    uint32_t a[16], b[16], get[] = {0xa0000};
    CHECK_EQ(request(c, h, get, 1, a), RL_OK);
    CHECK_EQ(request(c, u, get, 1, b), RL_OK);
    CHECK_EQ(a[0], 0xa0047);
    CHECK_EQ(b[0], 0xa0047);
    for (unsigned i = 3; i < 9; i++) {
        unsigned kind = i == 3 ? CTR_K_MEMBLOCK : CTR_K_EVENT;
        void *obj = ctr_handle_kind(ctr_self(c), a[i], kind);
        CHECK(obj && obj == ctr_handle_kind(ctr_self(c), b[i], kind));
        CHECK_EQ(ctr_handle_close(a[i]), CTR_OK);
        CHECK_EQ(ctr_handle_close(b[i]), CTR_OK);
    }
    CHECK_EQ(ctr_handle_close(h), CTR_OK);
    CHECK_EQ(ctr_handle_close(u), CTR_OK);
}

TEST(hid_supervisor_touch_block_uses_raw_then_point_order)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t h = service(c, "hid:SPVR"), out[16];
    CHECK(h);
    uint32_t set[] = {0x10200, 80, 60, 1000, 1050, 240, 180, 3040, 3080};
    CHECK_EQ(request(c, h, set, 9, out), RL_OK);
    CHECK_EQ(out[0], 0x10040);
    CHECK_EQ(out[1], CTR_OK);
    uint32_t cfg = service(c, "cfg:s"), internal = service(c, "cfg:i");
    CHECK(cfg && internal);
    uint32_t get[] = {0x4010082, 16, 0x40000, 0x10c, BUF};
    ctr_write32(BUF + 16, 0xdeadbeef);
    call(c, cfg, get);
    CHECK_EQ(ctr_read32(BUF), 1000u | (1050u << 16));
    CHECK_EQ(ctr_read32(BUF + 4), 80u | (60u << 16));
    CHECK_EQ(ctr_read32(BUF + 8), 3040u | (3080u << 16));
    CHECK_EQ(ctr_read32(BUF + 12), 240u | (180u << 16));
    CHECK_EQ(ctr_read32(BUF + 16), 0xdeadbeef);
    set[3] = 1024;
    call(c, h, set);
    CHECK_EQ(ctr_handle_close(h), CTR_OK);
    get[0] = 0x8010082;
    call(c, internal, get);
    CHECK_EQ(ctr_read32(BUF), 1024u | (1050u << 16));
    CHECK_EQ(ctr_handle_close(internal), CTR_OK);
    CHECK_EQ(ctr_handle_close(cfg), CTR_OK);
}

TEST(hid_user_cannot_write_touch_calibration)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t h = service(c, "hid:USER"), out[16];
    CHECK(h);
    uint32_t set[] = {0x10200, 80, 60, 1000, 1050, 240, 180, 3040, 3080};
    CHECK_EQ(request(c, h, set, 9, out), RL_PENDING);
    CHECK(ctr_p.exiting);
}

TEST(hid_supervisor_wide_word_stops_before_any_point_changes)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t h = service(c, "hid:SPVR"), out[16];
    CHECK(h);
    uint32_t set[] = {0x10200, 80, 60, 1000, 1050, 240, 180, 3040, 3080};
    call(c, h, set);
    uint8_t before[16], after[16];
    CHECK(ctr_hid_touch_calibration(before));
    set[1] = 82;
    set[8] |= 0x10000;
    CHECK_EQ(request(c, h, set, 9, out), RL_PENDING);
    CHECK(ctr_p.exiting);
    CHECK_EQ(ctr_p.exit_code, RL_EXIT_SOFTWARE);
    CHECK(ctr_hid_touch_calibration(after));
    CHECK_EQ(memcmp(before, after, sizeof before), 0);
}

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

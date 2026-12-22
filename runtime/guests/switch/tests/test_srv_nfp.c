/**
 * @file test_srv_nfp.c
 * @brief nfp:user as nn::nfp opens it: an interface that initializes,
 * finalizes and reports its state.
 */
#include "tc.h"

#include <relift/settings.h>

#include <stdio.h>
#include <unistd.h>

TEST(nfp_user_creates_an_interface_that_reports_its_state)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    tc_obj s = tc_open_service(c, heap, "nfp:user");
    CHECK(s.handle != 0);
    CHECK_EQ(tc_to_domain(c, &s), 0);
    tc_obj u;
    CHECK_EQ(tc_sub(c, s, tc_new(0), &u), 0);
    CHECK_EQ(tc_cmd(c, u, 0), 0);
    tc_res r = tc_send(c, u, tc_new(2));
    CHECK_EQ(r.result, 0);
    CHECK_EQ(tc_u32(&r, 0), 0);
    r = tc_send(c, u, tc_new(19));
    CHECK_EQ(r.result, 0);
    CHECK_EQ(tc_u32(&r, 0), 1);
    r = tc_send(c, u, tc_new(23));
    CHECK_EQ(r.result, 0);
    CHECK_EQ(r.ncopy, 1);
    CHECK_EQ(tc_send(c, u, tc_new(3)).result, RL_MAKE_RESULT(115, 64));
    CHECK_EQ(tc_cmd(c, u, 1), 0);
}

TEST(nfp_user_lists_the_virtual_reader_and_validates_its_handle)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    tc_obj mgr = tc_open_service(c, heap, "nfp:user"), u;
    CHECK_EQ(tc_sub(c, mgr, tc_new(0), &u), 0);
    CHECK_EQ(tc_cmd(c, u, 0), 0);
    tc_req q = tc_new(2);
    q.nb = 1;
    q.b_addr[0] = heap;
    q.b_size[0] = 8;
    tc_res r = tc_send(c, u, q);
    CHECK_EQ(r.result, 0);
    CHECK_EQ(tc_u32(&r, 0), 1);
    CHECK_EQ(rl_ld64(t_mem(), heap), 0);
    q = tc_new(3);
    tc_put64(&q, 1);
    CHECK_EQ(tc_send(c, u, q).result, RL_MAKE_RESULT(115, 64));
    q = tc_new(3);
    tc_put64(&q, 0);
    CHECK_EQ(tc_send(c, u, q).result, 0);
    q = tc_new(20);
    tc_put64(&q, 0);
    r = tc_send(c, u, q);
    CHECK_EQ(r.result, 0);
    CHECK_EQ(tc_u32(&r, 0), 1);
    CHECK_EQ(tc_cmd(c, u, 1), 0);
}

static tc_res device_call(rl_ctx *c, tc_obj u, uint32_t cmd, uint64_t addr, uint64_t size)
{
    tc_req q = tc_new(cmd);
    tc_put64(&q, 0);
    if (size) {
        q.nb = 1;
        q.b_addr[0] = addr;
        q.b_size[0] = size;
    }
    return tc_send(c, u, q);
}

TEST(nfp_user_mounts_a_synthetic_tag_and_signals_its_removal)
{
    char dir[512], tag[544];
    CHECK(t_mkdtemp(dir, sizeof dir, "nfp-XXXXXX"));
    CHECK(snprintf(tag, sizeof tag, "%s/orbit.rlnfc", dir) < (int)sizeof tag);
    const uint8_t fixture[54] = {
        'R', 'L', 'N', 'F', 'C', '0', '1', 0,
        0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
        0x12, 0x34, 0x56, 0x78, 0x21, 0x43, 0x65,
        'O', 'r', 'b', 'i', 't', 0,
    };
    FILE *fp = fopen(tag, "wb");
    CHECK(fp);
    CHECK_EQ(fwrite(fixture, 1, sizeof fixture, fp), sizeof fixture);
    CHECK_EQ(fclose(fp), 0);
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    tc_obj mgr = tc_open_service(c, heap, "nfp:user"), u;
    CHECK_EQ(tc_sub(c, mgr, tc_new(0), &u), 0);
    CHECK_EQ(tc_cmd(c, u, 0), 0);
    tc_res on = device_call(c, u, 17, 0, 0), off = device_call(c, u, 18, 0, 0);
    CHECK_EQ(on.result, 0);
    CHECK_EQ(off.result, 0);
    CHECK_EQ(on.ncopy, 1);
    CHECK_EQ(off.ncopy, 1);
    CHECK_EQ(device_call(c, u, 3, 0, 0).result, 0);
    tc_res state = device_call(c, u, 20, 0, 0);
    CHECK_EQ(tc_u32(&state, 0), 1);
    rl_st32(t_mem(), heap, on.copy[0]);
    CHECK_EQ(t_svc(c, SVC_WAIT_SYNCHRONIZATION, 0, heap, 1, 0, 0, 0), KR_TIMED_OUT);
    CHECK_EQ(rl_settings_set("nfc.tag", tag), RL_SETTING_OK);
    CHECK_EQ(t_svc(c, SVC_WAIT_SYNCHRONIZATION, 0, heap, 1, 0, 0, 0), KR_TIMED_OUT);
    CHECK_EQ(rl_settings_set("nfc.tap", "press"), RL_SETTING_OK);
    CHECK_EQ(t_svc(c, SVC_WAIT_SYNCHRONIZATION, 0, heap, 1, 0, 0, 0), 0);
    CHECK_EQ(device_call(c, u, 13, heap + 0x100, 0x58).result, 0);
    CHECK_EQ(memcmp(t_mem() + heap + 0x100, fixture + 8, 7), 0);
    CHECK_EQ(rl_ld8(t_mem(), heap + 0x10a), 7);
    CHECK_EQ(device_call(c, u, 5, 0, 0).result, 0);
    CHECK_EQ(device_call(c, u, 16, heap + 0x100, 0x40).result, 0);
    CHECK_EQ(memcmp(t_mem() + heap + 0x100, fixture + 15, 7), 0);
    CHECK_EQ(device_call(c, u, 14, heap + 0x100, 0x100).result, 0);
    CHECK_EQ(memcmp(t_mem() + heap + 0x15c, "Orbit", 6), 0);
    CHECK_EQ(device_call(c, u, 15, heap + 0x100, 0x40).result, 0);
    CHECK_EQ(rl_ld32(t_mem(), heap + 0x108), 216);
    rl_st32(t_mem(), heap, off.copy[0]);
    CHECK_EQ(rl_settings_set("nfc.remove", "press"), RL_SETTING_OK);
    CHECK_EQ(t_svc(c, SVC_WAIT_SYNCHRONIZATION, 0, heap, 1, 0, 0, 0), 0);
    state = device_call(c, u, 20, 0, 0);
    CHECK_EQ(tc_u32(&state, 0), 3);
    CHECK_EQ(device_call(c, u, 13, heap + 0x100, 0x58).result, RL_MAKE_RESULT(115, 73));
    CHECK_EQ(tc_cmd(c, u, 1), 0);
    CHECK_EQ(unlink(tag), 0);
    CHECK_EQ(rmdir(dir), 0);
}

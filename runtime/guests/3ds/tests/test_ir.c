/** @file test_ir.c
 * @brief 3dbrew IR Services command and event probes through srv:.
 */
#include "ctr_client.h"
#include "srv_hid.h"

TEST(iruser_shared_status_and_empty_queues_stay_disconnected)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t h = service(c, "ir:USER"), handle, out[16];
    CHECK(h);
    CHECK_EQ(ctr_memblock_create(0, CTR_PAGE, 3, 3, &handle), CTR_OK);
    ctr_memblock *block = ctr_handle_kind(ctr_self(c), handle, CTR_K_MEMBLOCK);
    CHECK(block);
    uint8_t *p = ctr_memblock_host(block);
    memset(p, 0xa5, CTR_PAGE);
    uint32_t init[] = {0x180182, CTR_PAGE, 65, 2, 64, 2, 4, 0, handle};
    init[3] = 0x20000001;
    CHECK_EQ(request(c, h, init, 9, out), RL_OK);
    CHECK(out[1] != CTR_OK);
    init[3] = 2;
    init[4] = CTR_PAGE - 65;
    CHECK_EQ(request(c, h, init, 9, out), RL_OK);
    CHECK(out[1] != CTR_OK);
    CHECK_EQ(p[0], 0xa5);
    init[4] = 64;
    call(c, h, init);
    CHECK_EQ(block->o.refs, 2);
    CHECK_EQ(p[8], 0);
    CHECK_EQ(p[9], 0);
    CHECK_EQ(p[14], 1);
    CHECK_EQ(p[0x18], 0);
    CHECK_EQ(p[0x28 + 65], 0);
    call(c, h, (uint32_t[]){0x1a0040, 0x10b});
    CHECK_EQ(p[11], 11);
    p[0x18] = p[0x28 + 65] = 2;
    call(c, h, (uint32_t[]){0x30000});
    CHECK_EQ(p[0x18], 0);
    CHECK_EQ(p[0x28 + 65], 2);
    call(c, h, (uint32_t[]){0x40000});
    CHECK_EQ(p[0x28 + 65], 0);
    CHECK_EQ(p[0x20], 0xa5);
    CHECK_EQ(p[0x30 + 65], 0xa5);
    ctr_event *events[3];
    for (unsigned i = 0; i < 3; i++) {
        uint32_t cmd[] = {(10 + i) << 16};
        uint32_t a = call(c, h, cmd), b = call(c, h, cmd);
        events[i] = ctr_handle_kind(ctr_self(c), a, CTR_K_EVENT);
        CHECK(events[i] && !events[i]->signaled);
        CHECK(events[i] == ctr_handle_kind(ctr_self(c), b, CTR_K_EVENT));
        for (unsigned j = 0; j < i; j++)
            CHECK(events[i] != events[j]);
        CHECK_EQ(ctr_handle_close(a), CTR_OK);
        CHECK_EQ(ctr_handle_close(b), CTR_OK);
    }
    ctr_ir_tick(ctr_ticks() + CTR_TICK_HZ);
    CHECK_EQ(p[8], 0);
    CHECK_EQ(p[0x18], 0);
    call(c, h, (uint32_t[]){0x20000});
    CHECK_EQ(block->o.refs, 1);
    init[0] = 0x10182;
    memset(p, 0x5a, CTR_PAGE);
    call(c, h, init);
    call(c, h, (uint32_t[]){0x1a0040, 5});
    call(c, h, (uint32_t[]){0x30000});
    call(c, h, (uint32_t[]){0x40000});
    for (unsigned i = 0; i < CTR_PAGE; i++)
        CHECK_EQ(p[i], 0x5a);
    CHECK_EQ(ctr_handle_close(h), CTR_OK);
    CHECK_EQ(block->o.refs, 1);
    CHECK_EQ(ctr_handle_close(handle), CTR_OK);
}

TEST(iru_led_and_sleep_controls_are_independent)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t h = service(c, "ir:u"), out[16], handle;
    CHECK(h);
    call(c, h, (uint32_t[]){0x10000});
    uint32_t set[] = {0xb0040, 1};
    CHECK_EQ(request(c, h, set, 2, out), RL_OK);
    CHECK_EQ(out[0], 0xb0040);
    CHECK_EQ(out[1], CTR_OK);
    const ctr_ir_lines *lines = ctr_ir_state();
    CHECK_EQ(lines->gpio, 0x10);
    CHECK_EQ(call(c, h, (uint32_t[]){0xc0000}), 0);
    call(c, h, (uint32_t[]){0xb0040, 0});
    CHECK_EQ(lines->gpio, 0);
    CHECK_EQ(call(c, h, (uint32_t[]){0x100000}), 0);
    call(c, h, (uint32_t[]){0x120040, 1});
    call(c, h, (uint32_t[]){0x110040, 0});
    CHECK_EQ(ctr_memblock_create(0, CTR_PAGE, 3, 3, &handle), CTR_OK);
    uint32_t rx[] = {0x500c2, CTR_PAGE, 8, 0, 0, handle};
    call(c, h, rx);
    CHECK_EQ(lines->io_state, 1);
    CHECK_EQ(lines->ier, 16);
    call(c, h, (uint32_t[]){0x60000});
    call(c, h, (uint32_t[]){0x110040, 1});
    call(c, h, rx);
    CHECK_EQ(lines->io_state, 0);
    CHECK_EQ(lines->ier, 0);
    call(c, h, (uint32_t[]){0x60000});
    CHECK_EQ(lines->io_state, 1);
    CHECK_EQ(lines->ier, 16);
    call(c, h, (uint32_t[]){0x120040, 0});
    CHECK_EQ(lines->io_state, 0);
    CHECK_EQ(lines->ier, 0);
    call(c, h, (uint32_t[]){0x120040, 1});
    call(c, h, (uint32_t[]){0x30042, 3, 0x3a, BUF});
    CHECK_EQ(lines->ier, 0);
    ctr_ir_tick(ctr_ticks() + CTR_TICK_HZ);
    CHECK_EQ(lines->ier, 16);
    CHECK_EQ(lines->io_state, 1);
    CHECK_EQ(ctr_handle_close(handle), CTR_OK);
    CHECK_EQ(ctr_handle_close(h), CTR_OK);
}

TEST(iru_rate_and_session_lifetime)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t h = service(c, "ir:u"), out[16];
    CHECK(h);
    call(c, h, (uint32_t[]){0x10000});
    CHECK_EQ(call(c, h, (uint32_t[]){0xa0000}), 6);
    CHECK_EQ(call(c, h, (uint32_t[]){0xf0000}), 1);
    for (unsigned n = 0; n < 256; n++) {
        CHECK_EQ(request(c, h, (uint32_t[]){0x90040, 0xff00 | n}, 2, out), RL_OK);
        CHECK_EQ(out[1], n >= 3 && n <= 18 ? CTR_OK : 0xe0e10fed);
        CHECK_EQ(call(c, h, (uint32_t[]){0xa0000}), n < 3 ? 6 : n > 18 ? 18 : n);
    }
    uint32_t second = service(c, "ir:u");
    CHECK(second);
    CHECK_EQ(service(c, "ir:u"), 0);
    CHECK_EQ(ctr_handle_close(second), CTR_OK);
    call(c, h, (uint32_t[]){0x20000});
    call(c, h, (uint32_t[]){0x10000});
    CHECK_EQ(call(c, h, (uint32_t[]){0xa0000}), 6);
    CHECK_EQ(ctr_handle_close(h), CTR_OK);
}

TEST(iru_receive_retains_the_block_until_cancel_or_shutdown)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t h = service(c, "ir:u"), handle, out[16];
    CHECK(h);
    call(c, h, (uint32_t[]){0x10000});
    uint32_t e = call(c, h, (uint32_t[]){0xe0000});
    ctr_event *ev = ctr_handle_kind(ctr_self(c), e, CTR_K_EVENT);
    CHECK(ev && !ev->signaled);
    CHECK_EQ(ctr_memblock_create(0, CTR_PAGE, 3, 3, &handle), CTR_OK);
    ctr_memblock *block = ctr_handle_kind(ctr_self(c), handle, CTR_K_MEMBLOCK);
    CHECK(block);
    uint32_t rx[] = {0x500c2, CTR_PAGE, 0, 0, 0, handle};
    CHECK_EQ(request(c, h, rx, 6, out), RL_OK);
    CHECK_EQ(out[1], 0xe0e10fec);
    rx[2] = CTR_PAGE + 1;
    CHECK_EQ(request(c, h, rx, 6, out), RL_OK);
    CHECK_EQ(out[1], 0xe0e10fec);
    rx[2] = 24;
    call(c, h, rx);
    CHECK_EQ(block->o.refs, 2);
    CHECK_EQ(call(c, h, (uint32_t[]){0xf0000}), 3);
    CHECK_EQ(call(c, h, (uint32_t[]){0x80000}), 1);
    CHECK_EQ(call(c, h, (uint32_t[]){0x70000}), 0);
    CHECK_EQ(request(c, h, rx, 6, out), RL_OK);
    CHECK_EQ(out[1], 0xe0210cca);
    CHECK_EQ(call(c, h, (uint32_t[]){0x60000}), 0);
    CHECK_EQ(request(c, h, (uint32_t[]){0x70000}, 1, out), RL_OK);
    CHECK_EQ(out[1], 0xc8810fef);
    CHECK_EQ(call(c, h, (uint32_t[]){0xf0000}), 1);
    CHECK_EQ(block->o.refs, 1);
    CHECK(!ev->signaled);
    call(c, h, rx);
    call(c, h, (uint32_t[]){0x20000});
    CHECK_EQ(block->o.refs, 1);
    CHECK(!ev->signaled);
    CHECK_EQ(ctr_handle_close(h), CTR_OK);
    CHECK_EQ(ctr_handle_close(handle), CTR_OK);
    CHECK_EQ(ctr_handle_close(e), CTR_OK);
}
TEST(iru_send_cancellation_preserves_the_unsignaled_event)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t h = service(c, "ir:u"), out[16];
    CHECK(h);
    call(c, h, (uint32_t[]){0x10000});
    CHECK_EQ(request(c, h, (uint32_t[]){0xd0000}, 1, out), RL_OK);
    CHECK_EQ(out[0], 0xd0042);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(out[2], 0);
    uint32_t e = out[3];
    ctr_event *ev = ctr_handle_kind(ctr_self(c), e, CTR_K_EVENT);
    CHECK(ev && !ev->signaled);
    uint32_t send[] = {0x30042, 2049, 0x801a, BUF};
    CHECK_EQ(request(c, h, send, 4, out), RL_OK);
    CHECK_EQ(out[1], 0xe0e10fec);
    send[1] = 3;
    send[2] = 0x3a;
    ctr_write32(BUF, 0x414243);
    CHECK_EQ(request(c, h, send, 4, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(out[2], send[2]);
    CHECK_EQ(out[3], BUF);
    CHECK_EQ(call(c, h, (uint32_t[]){0xf0000}), 2);
    CHECK_EQ(call(c, h, (uint32_t[]){0x80000}), 0);
    call(c, h, (uint32_t[]){0x40000});
    ctr_ir_tick(CTR_TICK_HZ);
    CHECK(!ev->signaled);
    CHECK_EQ(call(c, h, (uint32_t[]){0xf0000}), 1);
    uint64_t start = ctr_ticks();
    call(c, h, send);
    ctr_ir_tick(start + CTR_TICK_HZ / 1600);
    CHECK(!ev->signaled);
    ctr_ir_tick(ctr_ticks() + CTR_TICK_HZ / 1600 + 1);
    CHECK(ev->signaled);
    CHECK_EQ(call(c, h, (uint32_t[]){0xf0000}), 1);
    CHECK_EQ(ctr_handle_close(h), CTR_OK);
    CHECK_EQ(ctr_handle_close(e), CTR_OK);
}
TEST(irrst_publishes_extra_controls_to_a_guest_ring)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t h = service(c, "ir:rst"), out[16], addr = 0x10000000;
    CHECK(h);
    CHECK_EQ(request(c, h, (uint32_t[]){0x10000}, 1, out), RL_OK);
    CHECK_EQ(out[0], 0x10043);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(out[2], 0x4000000);
    uint32_t block = out[3], event = out[4];
    ctr_event *ev = ctr_handle_kind(ctr_self(c), event, CTR_K_EVENT);
    CHECK(ev && !ev->signaled);
    c->r[0] = block;
    c->r[1] = addr;
    c->r[2] = CTR_PERM_R;
    c->r[3] = CTR_PERM_DONTCARE;
    CHECK_EQ(svc(c, 0x1f), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    CHECK(rl_ports_set_script("1+1:p1.zl,1+1:p1.a,1+1:p1.cstick_x=1,1+1:p1.cstick_y=-1"));
    rl_ports_script_frame(1);
    CHECK_EQ(request(c, h, (uint32_t[]){0x20080, 9, 0}, 3, out), RL_OK);
    CHECK(out[1] != CTR_OK);
    CHECK_EQ(request(c, h, (uint32_t[]){0x20080, 22, 0}, 3, out), RL_OK);
    CHECK(out[1] != CTR_OK);
    uint64_t start = ctr_ticks();
    call(c, h, (uint32_t[]){0x20080, 10, 0});
    ctr_ir_tick(start + CTR_TICK_HZ / 100);
    CHECK(!ev->signaled);
    uint64_t now = ctr_ticks() + CTR_TICK_HZ / 100 + 1;
    ctr_ir_tick(now);
    CHECK(ev->signaled);
    uint32_t keys = CTR_KEY_ZL | CTR_KEY_CSTICK_RIGHT | CTR_KEY_CSTICK_DOWN;
    CHECK_EQ(ctr_read32(addr + 0x10), 0);
    CHECK_EQ(ctr_read32(addr + 0x18), keys);
    CHECK_EQ(ctr_read32(addr + 0x1c), keys);
    CHECK_EQ(ctr_read32(addr + 0x24), 0xff64009c);
    uint32_t tick = ctr_read32(addr);
    CHECK(tick);
    rl_ports_script_frame(2);
    now += CTR_TICK_HZ / 100 + 1;
    ctr_ir_tick(now);
    CHECK_EQ(ctr_read32(addr + 0x10), 1);
    CHECK_EQ(ctr_read32(addr + 0x30), keys);
    now += CTR_TICK_HZ * 7 / 100 + 1;
    ctr_ir_tick(now);
    CHECK_EQ(ctr_read32(addr + 0x10), 2);
    for (unsigned i = 0; i < 6; i++) {
        now += CTR_TICK_HZ / 100 + 1;
        ctr_ir_tick(now);
    }
    CHECK_EQ(ctr_read32(addr + 0x10), 0);
    CHECK_EQ(ctr_read32(addr + 8), tick);
    call(c, h, (uint32_t[]){0x30000});
    now += CTR_TICK_HZ / 100 + 1;
    ctr_ir_tick(now);
    CHECK_EQ(ctr_read32(addr + 0x10), 0);
    rl_ports_set_script("");
    CHECK_EQ(ctr_handle_close(h), CTR_OK);
    CHECK_EQ(ctr_handle_close(event), CTR_OK);
    CHECK_EQ(ctr_handle_close(block), CTR_OK);
}

TEST(iru_first_event_handle_after_send_completion_is_signaled)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t h = service(c, "ir:u");
    CHECK(h);
    call(c, h, (uint32_t[]){0x10000});
    call(c, h, (uint32_t[]){0x30042, 3, 0x3a, BUF});
    ctr_ir_tick(ctr_ticks() + CTR_TICK_HZ);
    uint32_t e = call(c, h, (uint32_t[]){0xd0000});
    ctr_event *ev = ctr_handle_kind(ctr_self(c), e, CTR_K_EVENT);
    CHECK(ev && ev->signaled);
    CHECK_EQ(ctr_handle_close(e), CTR_OK);
    CHECK_EQ(ctr_handle_close(h), CTR_OK);
}

TEST(irrst_buttons_do_not_appear_in_the_ordinary_pad)
{
    if (!T_FIXTURE(boot()))
        return;
    ctr_hid_set_clock(false);
    rl_ctx *c = caller();
    uint32_t h = service(c, "hid:USER"), out[16], addr = 0x10000000;
    CHECK(h);
    CHECK_EQ(request(c, h, (uint32_t[]){0xa0000}, 1, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    c->r[0] = out[3];
    c->r[1] = addr;
    c->r[2] = CTR_PERM_R;
    c->r[3] = CTR_PERM_DONTCARE;
    CHECK_EQ(svc(c, 0x1f), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    ctr_hid_input in = { .keys = CTR_KEY_A | CTR_KEY_ZL | CTR_KEY_ZR | CTR_KEY_CSTICK_RIGHT };
    ctr_lock();
    ctr_hid_sample(&in);
    ctr_unlock();
    uint32_t i = ctr_read32(addr + 0x10);
    CHECK(i < 8);
    CHECK_EQ(ctr_read32(addr + 0x1c), CTR_KEY_A);
    CHECK_EQ(ctr_read32(addr + 0x28 + i * 16), CTR_KEY_A);
    for (i = 3; i < 9; i++)
        CHECK_EQ(ctr_handle_close(out[i]), CTR_OK);
    CHECK_EQ(ctr_handle_close(h), CTR_OK);
}

static void opposite_wait(bool sending)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t h = service(c, "ir:u");
    CHECK(h);
    call(c, h, (uint32_t[]){0x10000});
    if (sending) {
        call(c, h, (uint32_t[]){0x30042, 2048, 0x800a, BUF});
    } else {
        uint32_t handle;
        CHECK_EQ(ctr_memblock_create(0, CTR_PAGE, 3, 3, &handle), CTR_OK);
        call(c, h, (uint32_t[]){0x500c2, CTR_PAGE, 24, 0, 0, handle});
    }
    ctr_write32(ctr_cmdbuf(ctr_self(c)), sending ? 0x60000 : 0x40000);
    c->r[0] = h;
    CHECK_EQ(svc(c, 0x32), RL_PENDING);
    CHECK(ctr_p.exiting);
    CHECK_EQ(ctr_p.exit_code, RL_EXIT_SOFTWARE);
}

TEST(iru_receive_wait_during_send_stops_by_name) { opposite_wait(true); }
TEST(iru_send_wait_during_receive_stops_by_name) { opposite_wait(false); }

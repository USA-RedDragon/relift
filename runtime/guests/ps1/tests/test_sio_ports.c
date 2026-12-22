#include "runner.h"
#include "ps1.h"

static uint32_t read_io(rl_ps1 *m, unsigned address, unsigned width)
{
    uint32_t v = UINT32_MAX;
    rl_ps1_read(m, address, width, &v);
    return v;
}

/**
 * coverage: ps1/registers 0x1F801054 0x1F801058 0x1F80105A 0x1F80105C 0x1F80105E
 */
TEST(sio1_registers_are_independent_and_width_aware)
{
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    CHECK_EQ(read_io(m, 0x1f801054, 4), 5u);
    CHECK(rl_ps1_write(m, 0x1f801048, 2, 0xd));
    CHECK(rl_ps1_write(m, 0x1f801058, 4, 0x00050137));
    CHECK(rl_ps1_write(m, 0x1f801059, 1, 2));
    CHECK_EQ(read_io(m, 0x1f801058, 4), 0x00050237u);
    CHECK_EQ(read_io(m, 0x1f801059, 1), 2u);
    CHECK_EQ(read_io(m, 0x1f801048, 2), 0xdu);
    CHECK(rl_ps1_write(m, 0x1f80105c, 4, 0x98765432));
    CHECK_EQ(read_io(m, 0x1f80105c, 4), 0x98765432u);
    CHECK_EQ(read_io(m, 0x1f80105e, 2), 0x9876u);
    CHECK(rl_ps1_write(m, 0x1f80105a, 1, 0x40));
    CHECK_EQ(read_io(m, 0x1f801058, 4), 0u);
    CHECK_EQ(read_io(m, 0x1f80105c, 4), 0u);
    rl_ps1_destroy(m);
}

struct tx_capture { unsigned count; uint8_t byte; };

static void capture_tx(void *user, uint8_t byte)
{
    struct tx_capture *tx = user;
    tx->count++;
    tx->byte = byte;
}

/**
 * coverage: ps1/registers 0x1F801050
 */
TEST(sio1_fifo_preview_and_enabled_transmit)
{
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    struct tx_capture tx = {0};
    rl_ps1_set_sio1_tx(m, capture_tx, &tx);
    CHECK(rl_ps1_write(m, 0x1f801050, 1, 0xef));
    CHECK_EQ(tx.count, 0u);
    rl_ps1_sio1_rx(m, 0xfe);
    CHECK_EQ(read_io(m, 0x1f801054, 4), 5u);
    CHECK(rl_ps1_write(m, 0x1f80105a, 2, 5));
    CHECK(rl_ps1_write(m, 0x1f801050, 4, 0x12345678));
    CHECK_EQ(tx.count, 1u);
    CHECK_EQ(tx.byte, 0x78u);
    CHECK(rl_ps1_write(m, 0x1f801051, 1, 0x99));
    CHECK_EQ(tx.count, 1u);
    for (unsigned i = 1; i <= 9; i++)
        rl_ps1_sio1_rx(m, (uint8_t)i);
    CHECK_EQ(read_io(m, 0x1f801054, 4), 0x17u);
    CHECK_EQ(read_io(m, 0x1f801050, 4), 0x04030201u);
    CHECK_EQ(read_io(m, 0x1f801051, 1), 3u);
    CHECK_EQ(read_io(m, 0x1f801050, 2), 0x0302u);
    CHECK(rl_ps1_write(m, 0x1f80105a, 2, 0x15));
    CHECK_EQ(read_io(m, 0x1f801054, 4), 7u);
    for (unsigned i = 3; i <= 8; i++)
        CHECK_EQ(read_io(m, 0x1f801050, 1), i);
    CHECK_EQ(read_io(m, 0x1f801054, 4), 5u);
    rl_ps1_sio1_rx(m, 0xff);
    CHECK(rl_ps1_write(m, 0x1f80105a, 2, 0x40));
    CHECK_EQ(read_io(m, 0x1f801054, 4), 5u);
    rl_ps1_destroy(m);
}

static uint8_t pad_xfer(rl_ps1 *m, uint64_t *now, uint8_t sent, bool *ack)
{
    rl_ps1_write(m, 0x1f801040, 1, sent);
    rl_ps1_set_now(m, *now += 8u * 0x88u + 0x40u);
    *ack = (read_io(m, 0x1f801044, 4) & 0x80u) != 0;
    uint8_t received = (uint8_t)read_io(m, 0x1f801040, 1);
    rl_ps1_set_now(m, *now += 200u);
    return received;
}

static bool pad_exchange(rl_ps1 *m, uint64_t *now, unsigned port,
                         const uint8_t *cmd, const uint8_t *response, unsigned n)
{
    bool ok = true;
    rl_ps1_write(m, 0x1f80104a, 2, 3u | (port << 13));
    for (unsigned i = 0; i < n; i++) {
        bool ack;
        uint8_t got = pad_xfer(m, now, cmd[i], &ack);
        if (got != response[i] || ack != (i + 1u < n))
            ok = false;
    }
    rl_ps1_write(m, 0x1f80104a, 2, 0);
    return ok;
}

struct rumble_capture { unsigned count; uint32_t pad; uint8_t small, large; };

static void capture_rumble(void *user, uint32_t pad, uint8_t small, uint8_t large)
{
    struct rumble_capture *motors = user;
    motors->count++;
    motors->pad = pad;
    motors->small = small;
    motors->large = large;
}

/**
 * coverage: ps1/modes sio.pad.id sio.pad.config
 */
TEST(dualshock_wire_poll_config_queries_lock_and_port_isolation)
{
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    uint64_t now = 0;
    CHECK(rl_ps1_write(m, 0x1f801048, 2, 0xd));
    CHECK(rl_ps1_write(m, 0x1f80104e, 2, 0x88));
    rl_ps1_set_pad(m, 0, true, 0x4006);
    rl_ps1_set_pad(m, 1, true, 0x0020);
    rl_ps1_set_pad_sticks(m, 0, 0x14, 0x38, 0x84, 0xdf);
    static const uint8_t poll[9] = {1, 0x42};
    static const uint8_t enter[5] = {1, 0x43, 0, 1};
    static const uint8_t digital[] = {0xff, 0x41, 0x5a, 0xff, 0xbf};
    static const uint8_t analog[] = {0xff, 0x73, 0x5a, 0xf9, 0xbf, 0x14, 0x38, 0x84, 0xdf};
    static const uint8_t config[] = {0xff, 0xf3, 0x5a, 0xf9, 0xbf, 0x14, 0x38, 0x84, 0xdf};
    static const uint8_t zeros[9] = {0xff, 0xf3, 0x5a};
    static const uint8_t query45[] = {0xff, 0xf3, 0x5a, 1, 2, 1, 2, 1, 0};
    static const uint8_t query46[] = {0xff, 0xf3, 0x5a, 0, 0, 1, 1, 1, 0x14};
    static const uint8_t query47[] = {0xff, 0xf3, 0x5a, 0, 0, 2, 0, 1, 0};
    static const uint8_t query48[] = {0xff, 0xf3, 0x5a, 0, 0, 0, 0, 1, 0};
    static const uint8_t query4c[] = {0xff, 0xf3, 0x5a, 0, 0, 0, 7, 0, 0};
    static const uint8_t other[] = {0xff, 0x41, 0x5a, 0xdf, 0xff};
    CHECK(pad_exchange(m, &now, 0, enter, digital, sizeof digital));
    CHECK(pad_exchange(m, &now, 0, poll, config, sizeof config));
    CHECK(pad_exchange(m, &now, 0, (uint8_t[9]){1, 0x44, 0, 1, 3}, zeros, 9));
    CHECK(pad_exchange(m, &now, 0, (uint8_t[9]){1, 0x45}, query45, 9));
    CHECK(pad_exchange(m, &now, 0, (uint8_t[9]){1, 0x46, 0, 1}, query46, 9));
    CHECK(pad_exchange(m, &now, 0, (uint8_t[9]){1, 0x47}, query47, 9));
    CHECK(pad_exchange(m, &now, 0, (uint8_t[9]){1, 0x48}, query48, 9));
    CHECK(pad_exchange(m, &now, 0, (uint8_t[9]){1, 0x4c, 0, 1}, query4c, 9));
    CHECK(pad_exchange(m, &now, 0, (uint8_t[9]){1, 0x4d, 0, 1, 0, 255, 255, 255, 255},
                       (uint8_t[9]){255, 0xf3, 0x5a, 255, 255, 255, 255, 255, 255}, 9));
    CHECK(pad_exchange(m, &now, 0, (uint8_t[9]){1, 0x4d, 0, 1, 0, 255, 255, 255, 255},
                       (uint8_t[9]){255, 0xf3, 0x5a, 1, 0, 255, 255, 255, 255}, 9));
    CHECK(pad_exchange(m, &now, 0, (uint8_t[9]){1, 0x43}, zeros, 9));
    CHECK(rl_ps1_pad_analog_button(m, 0));
    CHECK(pad_exchange(m, &now, 0, poll, analog, sizeof analog));
    struct rumble_capture motors = {0};
    rl_ps1_set_rumble_hook(m, capture_rumble, &motors);
    const uint8_t rumble[9] = {1, 0x42, 0, 0x7b, 3};
    CHECK(pad_exchange(m, &now, 0, rumble, analog, sizeof analog));
    CHECK_EQ(motors.count, 2u);
    CHECK_EQ(motors.pad, 0u);
    CHECK_EQ(motors.small, 255u);
    CHECK_EQ(motors.large, 0x7bu);
    CHECK(pad_exchange(m, &now, 0, rumble, analog, sizeof analog));
    CHECK_EQ(motors.count, 2u);
    CHECK(pad_exchange(m, &now, 1, poll, other, sizeof other));
    rl_ps1_destroy(m);
}

/**
 * coverage: ps1/modes sio.pad.multitap
 */
TEST(multitap_manual_slots_have_independent_exchanges)
{
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    uint64_t now = 0;
    CHECK(rl_ps1_write(m, 0x1f801048, 2, 0xd));
    CHECK(rl_ps1_write(m, 0x1f80104e, 2, 0x88));
    rl_ps1_set_pad(m, 0, true, 0x4000);
    rl_ps1_set_tap_pad(m, 0, 1, true, 0x0080);
    rl_ps1_set_tap_pad(m, 0, 3, true, 0x0008);
    rl_ps1_set_tap_pad(m, 1, 1, true, 0x0100);
    static const uint8_t a[5] = {1, 0x42};
    static const uint8_t b[5] = {2, 0x42};
    static const uint8_t d[5] = {4, 0x42};
    static const uint8_t absent[] = {0xff};
    CHECK(pad_exchange(m, &now, 0, b, absent, 1));
    rl_ps1_set_multitap(m, 0, true);
    CHECK(pad_exchange(m, &now, 0, b, (uint8_t[5]){0xff, 0x41, 0x5a, 0x7f, 0xff}, 5));
    CHECK(pad_exchange(m, &now, 0, a, (uint8_t[5]){0xff, 0x41, 0x5a, 0xff, 0xbf}, 5));
    CHECK(pad_exchange(m, &now, 0, d, (uint8_t[5]){0xff, 0x41, 0x5a, 0xf7, 0xff}, 5));
    CHECK(pad_exchange(m, &now, 0, (uint8_t[]){3}, absent, 1));
    CHECK(pad_exchange(m, &now, 0, (uint8_t[]){5}, absent, 1));
    CHECK(pad_exchange(m, &now, 0, (uint8_t[]){0x82}, absent, 1));
    CHECK(pad_exchange(m, &now, 1, b, absent, 1));
    rl_ps1_set_multitap(m, 1, true);
    CHECK(pad_exchange(m, &now, 1, b, (uint8_t[5]){0xff, 0x41, 0x5a, 0xff, 0xfe}, 5));
    rl_ps1_destroy(m);
}

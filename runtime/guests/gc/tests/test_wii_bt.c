/** @file test_wii_bt.c
 * @brief USB transfers from the guest Bluetooth stack's perspective.
 */
#include "runner.h"
#include "wii_bt.h"
#include <string.h>

TEST(wii_bt_reset_scan_and_incoming_link)
{
    rl_wii_bt *bt = rl_wii_bt_create();
    CHECK(bt);
    uint8_t p[260];
    CHECK(!rl_wii_bt_transfer(bt, 0x81, p, sizeof p));
    CHECK(rl_wii_bt_transfer(bt, 0, (uint8_t[]){3, 12, 0}, 3) == 3);
    CHECK(rl_wii_bt_transfer(bt, 0x81, p, 1) < 0);
    CHECK(rl_wii_bt_transfer(bt, 0x81, p, sizeof p) == 6);
    CHECK(!memcmp(p, (uint8_t[]){14, 4, 1, 3, 12, 0}, 6));
    CHECK(rl_wii_bt_transfer(bt, 0, (uint8_t[]){0x1a, 12, 1, 2}, 4) == 4);
    CHECK(rl_wii_bt_transfer(bt, 0x81, p, sizeof p) == 6);
    rl_wii_bt_tick(bt, 250);
    CHECK(rl_wii_bt_transfer(bt, 0x81, p, sizeof p) == 12);
    CHECK(!memcmp(p, (uint8_t[]){4, 10, 1, 1, 0, 0, 0, 2, 4, 0x25, 0, 1}, 12));
    CHECK(rl_wii_bt_transfer(bt, 0, (uint8_t[]){9, 4, 7, 1, 1, 0, 0, 0, 2, 0}, 10) == 10);
    CHECK(rl_wii_bt_transfer(bt, 0x81, p, sizeof p) == 6 && p[0] == 15);
    CHECK(rl_wii_bt_transfer(bt, 0x81, p, sizeof p) == 13 && p[0] == 3 && p[3] == 1);
    rl_wii_bt_tick(bt, 500);
    CHECK(rl_wii_bt_transfer(bt, 0x82, p, sizeof p) == 16);
    CHECK(!memcmp(p + 8, (uint8_t[]){2, 1, 4, 0, 17, 0, 64, 0}, 8));
    rl_wii_bt_destroy(bt);
}

TEST(wii_bt_outgoing_link_l2cap_hid_and_flow_control)
{
    rl_wii_bt *bt = rl_wii_bt_create();
    uint8_t p[260];
    uint8_t connect[16] = {5, 4, 13, 2, 1, 0, 0, 0, 2};
    CHECK(rl_wii_bt_transfer(bt, 0, connect, sizeof connect) == 16);
    CHECK(rl_wii_bt_transfer(bt, 0x81, p, sizeof p) == 6 && p[0] == 15);
    CHECK(rl_wii_bt_transfer(bt, 0x81, p, sizeof p) == 13 && p[0] == 3 && p[3] == 2);
    uint8_t open[] = {2, 32, 12, 0, 8, 0, 1, 0, 2, 77, 4, 0, 19, 0, 0x88, 0};
    CHECK(rl_wii_bt_transfer(bt, 2, open, sizeof open) == 16);
    CHECK(rl_wii_bt_transfer(bt, 0x81, p, sizeof p) == 7 && p[0] == 19 && p[3] == 2);
    CHECK(rl_wii_bt_transfer(bt, 0x82, p, sizeof p) == 20);
    CHECK(!memcmp(p + 8, (uint8_t[]){3, 77, 8, 0, 65, 0, 0x88, 0, 0, 0, 0, 0}, 12));
    CHECK(rl_wii_bt_transfer(bt, 0x82, p, sizeof p) >= 16 && p[8] == 4 && p[12] == 0x88);
    uint8_t status[] = {2, 32, 7, 0, 3, 0, 65, 0, 0xa2, 0x15, 0};
    CHECK(rl_wii_bt_transfer(bt, 2, status, sizeof status) == 11);
    CHECK(rl_wii_bt_transfer(bt, 0x82, p, sizeof p) == 16);
    CHECK(p[6] == 0x88 && p[8] == 0xa1 && p[9] == 0x20);
    CHECK(rl_wii_bt_transfer(bt, 2, status, 10) < 0);
    CHECK(rl_wii_bt_transfer(bt, 0, connect, 4) < 0);
    rl_wii_bt_destroy(bt);
}

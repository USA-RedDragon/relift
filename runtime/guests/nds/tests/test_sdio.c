/** @file test_sdio.c
 * @brief Hardware-visible offline SDIO enumeration and DSP host port transfers without executing any firmware.
 */
#include "ndst.h"
#include "nds_int.h"

#define SDIO 0x04004A00u
#define I2C 0x04004500u

static ndst *ports(void)
{
    ndst *t = ndst_new();
    rl_nds_set_dsi(t->m, true);
    return t;
}

static uint32_t io_command(ndst *t, uint16_t command, uint32_t arg)
{
    w7(t, SDIO + 0x1C, 4, 0);
    w7(t, SDIO + 4, 4, arg);
    w7(t, SDIO, 2, command);
    ndst_both(t, rl_sched_now(t->k[RL_NDS_ARM7]) + 20000);
    return r7(t, SDIO + 12, 4);
}

TEST(dsi_sdio_no_radio_before_power_then_cmd5_and_cmd52)
{
    ndst *t = ports();
    w7(t, SDIO + 0x24, 2, 0x100);
    CHECK_EQ(io_command(t, 5, 0), 0);
    static const uint16_t enable[] = {0x8294, 0x8030, 0x8110};
    for (unsigned i = 0; i < 3; i++) {
        w7(t, I2C, 2, enable[i]);
        ndst_both(t, rl_sched_now(t->k[RL_NDS_ARM7]) + 2000);
        CHECK(r7(t, I2C, 2) & 0x1000);
    }
    w7(t, SDIO + 0x24, 2, 0x100);
    CHECK_EQ(io_command(t, 5, 0x00FF8000) >> 28, 9);
    CHECK_EQ(io_command(t, 3, 0) >> 16, 1);
    io_command(t, 7, 1u << 16);
    CHECK_EQ(r7(t, SDIO + 2, 2), 0x100);
    CHECK_EQ(io_command(t, 52, 3u << 9) & 2, 0);
    CHECK_EQ(io_command(t, 52, 0x88000402) & 255, 2);
    CHECK_EQ(io_command(t, 52, 3u << 9) & 2, 2);
    CHECK_EQ(io_command(t, 52, 0x20000000) & 0x200, 0x200);
    CHECK_EQ(io_command(t, 52, 0x10Au << 9) & 255, 0x11);
    CHECK_EQ(io_command(t, 52, 0x110u << 9) & 255, 128);
    w7(t, SDIO + 2, 2, 0x40A);
    CHECK_EQ(r7(t, SDIO + 2, 2), 0x10A);
    w7(t, SDIO + 2, 2, 0);
    CHECK_EQ(io_command(t, 52, 0x88022004) & 255, 4);
    CHECK_EQ(io_command(t, 52, 0x110u << 9) & 255, 4);
    w7(t, SDIO + 0x20, 4, ~1u);
    io_command(t, 53, (1u << 26) | (0x1100u << 9) | 4);
    CHECK_EQ(r7(t, SDIO + 0x30, 2), 0x420);
    CHECK_EQ(r7(t, SDIO + 0x30, 2), 0x271);
    CHECK(r7(t, 0x0400021C, 4) & (1u << 10));
    w7(t, SDIO + 0xD8, 2, 2);
    w7(t, SDIO + 0x100, 2, 2);
    w7(t, 0x04004104, 4, SDIO + 0x10C);
    w7(t, 0x04004108, 4, 0x02000000);
    w7(t, 0x0400410C, 4, 1);
    w7(t, 0x04004110, 4, 1);
    w7(t, 0x0400411C, 4, 0x89004000u);
    io_command(t, 53, (1u << 26) | (0x1100u << 9) | 4);
    CHECK_EQ(r7(t, 0x02000000, 4), 0x02710420);
    rl_nds_dsi_set_ext(t->m, 0x8307F100u, 0x93FFFB06u & ~(1u << 19));
    CHECK_EQ(r7(t, SDIO + 2, 2), 0);
}

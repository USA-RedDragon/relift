/** @file test_camera.c
 * @brief DSi ARM7 I2C sensor selection, ARM9 image transfer, clock and NDMA control with a grayscale test source.
 */
#include "ndst.h"

#define CAM 0x04004200u
#define CTRL (CAM + 2)
#define DATA (CAM + 4)
#define SOFS (CAM + 16)
#define EOFS (CAM + 20)
#define CLK 0x04004004u
#define BUS 0x04004500u
#define IF9 0x04000214u
#define DMA(r) (0x04004104u + 4u * (r))

static void wait_cam(ndst *t, uint64_t ticks)
{
    ndst_both(t, rl_sched_now(t->k[RL_NDS_ARM7]) + ticks);
    (void)r9(t, IF9, 4);
    (void)r7(t, IF9, 4);
}

static uint32_t byte_cam(ndst *t, unsigned cnt, uint8_t data)
{
    w7(t, BUS, 2, (0x80u | cnt) << 8 | data);
    wait_cam(t, 1600);
    return r7(t, BUS, 2);
}

static void address(ndst *t, uint8_t dev, uint16_t reg)
{
    CHECK(byte_cam(t, 2, dev) & 0x1000);
    CHECK(byte_cam(t, 0, (uint8_t)(reg >> 8)) & 0x1000);
    CHECK(byte_cam(t, 0, (uint8_t)reg) & 0x1000);
}

static void sensor_write(ndst *t, uint8_t dev, uint16_t reg, uint16_t word)
{
    address(t, dev, reg);
    CHECK(byte_cam(t, 0, (uint8_t)(word >> 8)) & 0x1000);
    CHECK(byte_cam(t, 1, (uint8_t)word) & 0x1000);
}

static unsigned sensor_read(ndst *t, uint8_t dev, uint16_t reg)
{
    address(t, dev, reg);
    if (!(byte_cam(t, 2, dev | 1) & 0x1000))
        return 0xFFFF;
    unsigned high = byte_cam(t, 0x30, 0) & 255;
    return (high << 8) | (byte_cam(t, 0x21, 0) & 255);
}

static ndst *cameras(void)
{
    ndst *t = ndst_new();
    rl_nds_set_dsi(t->m, true);
    w9(t, CAM, 2, 0x22);
    w9(t, CLK, 2, 0x104);
    return t;
}

TEST(camera_sensor_clocks_id_standby_and_independent_mcu_windows)
{
    ndst *t = cameras();
    w9(t, CLK, 2, 4);
    CHECK(!(byte_cam(t, 3, 0x78) & 0x1000));
    w9(t, CLK, 2, 0x104);
    CHECK_EQ(sensor_read(t, 0x78, 0), 0x2280);
    CHECK_EQ(sensor_read(t, 0x7A, 0), 0x2280);
    CHECK(!(byte_cam(t, 3, 0xA0) & 0x1000));
    CHECK(!(byte_cam(t, 3, 0xE0) & 0x1000));
    CHECK_EQ(sensor_read(t, 0x78, 0x18), 0x4029);
    sensor_write(t, 0x78, 0x18, 0x4028);
    CHECK_EQ(sensor_read(t, 0x78, 0x18), 0x28);
    CHECK_EQ(sensor_read(t, 0x78, 0x301A) & 4, 4);
    CHECK_EQ(sensor_read(t, 0x7A, 0x18), 0x4029);
    sensor_write(t, 0x78, 0x98C, 0x2703);
    sensor_write(t, 0x78, 0x990, 256);
    sensor_write(t, 0x78, 0x992, 192);
    CHECK_EQ(sensor_read(t, 0x78, 0x990), 256);
    CHECK_EQ(sensor_read(t, 0x78, 0x992), 192);
    w9(t, CAM, 2, 0);
    CHECK(!(byte_cam(t, 3, 0x78) & 0x1000));
}

TEST(camera_greyscale_trim_read_protection_irq_and_flush)
{
    ndst *t = cameras();
    sensor_write(t, 0x78, 0x18, 0x28);
    sensor_write(t, 0x78, 0x1A, 0x250);
    w9(t, SOFS, 4, 0x00010001);
    w9(t, EOFS, 4, 0x00010002);
    w9(t, CTRL, 2, 0xC800);
    w9(t, CTRL, 2, 0xA80F);
    w9(t, EOFS, 4, 0x70020);
    CHECK_EQ(r9(t, CTRL, 2), 0xC800);
    CHECK_EQ(r9(t, SOFS, 4), 0x10000);
    CHECK_EQ(r9(t, EOFS, 4), 0x10002);
    wait_cam(t, RL_NDS_TICK_HZ / 30 + 1000);
    CHECK(r9(t, IF9, 4) & (1u << 25));
    CHECK_EQ(r9(t, DATA, 4), 0x80408040u);
    CHECK_EQ(r9(t, DATA, 4), 0x80408040u);
    (void)r9(t, DATA, 4);
    CHECK(r9(t, CTRL, 2) & 0x10);
    w9(t, CTRL, 2, 0x20);
    CHECK(!(r9(t, CTRL, 2) & 0x30));
    w9(t, CTRL, 2, 0xE000);
    wait_cam(t, RL_NDS_TICK_HZ / 30 + 1000);
    CHECK_EQ(r9(t, DATA, 4), 0xA108A108u);
}

TEST(camera_ndma_reads_two_trimmed_rows_in_one_request)
{
    ndst *t = cameras();
    sensor_write(t, 0x7A, 0x18, 0x28);
    sensor_write(t, 0x7A, 0x1A, 0x250);
    sensor_write(t, 0x7A, 0x98C, 0x2717);
    sensor_write(t, 0x7A, 0x990, 0x25);
    w9(t, DMA(0), 4, DATA);
    w9(t, DMA(1), 4, 0x02000000);
    w9(t, DMA(2), 4, 2);
    w9(t, DMA(3), 4, 2);
    w9(t, DMA(6), 4, 0x8B004000u);
    w9(t, EOFS, 4, 0x10000);
    w9(t, CTRL, 2, 0xC001);
    wait_cam(t, RL_NDS_TICK_HZ / 30 + 20000);
    CHECK_EQ(r9(t, 0x02000000, 4), 0x80C080C0u);
    CHECK_EQ(r9(t, 0x02000004, 4), 0x80C080C0u);
    CHECK_EQ(r9(t, DMA(6), 4) >> 31, 0);
}

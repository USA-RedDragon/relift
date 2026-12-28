/** @file test_camera.c
 * @brief DSi ARM7 I2C sensor selection, ARM9 image transfer, clock and NDMA control with a grayscale test source.
 */
#include "ndst.h"

#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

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

TEST(camera_aptina_i2c_addresses_route_independently)
{
    static const struct {
        uint8_t address;
        uint16_t divisor;
    } devices[] = {{0x7A, 0x0123}, {0x78, 0x0456}};
    ndst *t = cameras();
    for (size_t i = 0; i < sizeof devices / sizeof devices[0]; ++i) {
        uint8_t addr = devices[i].address;
        CHECK(byte_cam(t, 3, addr) & 0x1000);
        CHECK(byte_cam(t, 3, addr | 1) & 0x1000);
        CHECK_EQ(sensor_read(t, addr, 0), 0x2280);
        CHECK_EQ(sensor_read(t, addr, 0x10), 0x0366);
        sensor_write(t, addr, 0x10, devices[i].divisor);
    }
    for (size_t i = 0; i < sizeof devices / sizeof devices[0]; ++i)
        CHECK_EQ(sensor_read(t, devices[i].address, 0x10), devices[i].divisor);
    CHECK(!(byte_cam(t, 3, 0x76) & 0x1000));
    CHECK(!(byte_cam(t, 3, 0x7C) & 0x1000));
}

TEST(camera_mt9v113_documented_register_fields)
{
    static const struct {
        uint16_t reg, initial, write, expected;
    } fields[] = {
        {0x0000, 0x2280, 0xFFFF, 0x2280},
        {0x0010, 0x0366, 0xFFFF, 0x3FFF},
        {0x001E, 0x0400, 0xFFFF, 0x0777},
        {0x0022, 0x0438, 0x1234, 0x1234},
        {0x0028, 0x0001, 0xFFFE, 0x0000},
        {0x0102, 0x01FF, 0xFFFF, 0x03FF},
        {0x0104, 0x01FF, 0xFE55, 0x0255},
        {0x3002, 0x0004, 0xFFFF, 0x07FF},
        {0x3006, 0x04BB, 0xF123, 0x0123},
        {0x3028, 0x000B, 0xFFFF, 0x007F},
        {0x3032, 0x0100, 0xF3FF, 0x0300},
        {0x3210, 0x01B0, 0xFFFF, 0x05B8},
        {0x322C, 0x0800, 0xE456, 0x0456},
        {0x326C, 0x0A08, 0xFFFF, 0x7FFF},
        {0x3580, 0x1300, 0x3456, 0x3456},
        {0x3582, 0x0E00, 0x789A, 0x789A},
        {0x3642, 0x025C, 0xFFFF, 0x07FF},
        {0x3644, 0x0324, 0xF456, 0x0456},
    };
    ndst *t = cameras();
    CHECK_EQ(sensor_read(t, 0x78, 0x3210), 0xFFFF);
    CHECK_EQ(sensor_read(t, 0x7A, 0x3002), 4);
    sensor_write(t, 0x78, 0x18, 0x28);
    sensor_write(t, 0x7A, 0x18, 0x28);
    for (size_t i = 0; i < sizeof fields / sizeof fields[0]; i++) {
        CHECK_EQ(sensor_read(t, 0x78, fields[i].reg), fields[i].initial);
        sensor_write(t, 0x78, fields[i].reg, fields[i].write);
        CHECK_EQ(sensor_read(t, 0x78, fields[i].reg), fields[i].expected);
        CHECK_EQ(sensor_read(t, 0x7A, fields[i].reg), fields[i].initial);
    }
    sensor_write(t, 0x78, 0x3022, 0xFFFF);
    CHECK_EQ(sensor_read(t, 0x78, 0x3022), 0x0101);
    CHECK_EQ(sensor_read(t, 0x78, 0x301A) & 0x8204, 0x8204);
    CHECK_EQ(sensor_read(t, 0x7A, 0x301A) & 0x8204, 4);
    sensor_write(t, 0x78, 0x301A, 0);
    CHECK_EQ(sensor_read(t, 0x78, 0x3022), 0);
    CHECK_EQ(sensor_read(t, 0x78, 0x301A) & 4, 4);
    sensor_write(t, 0x78, 0x98C, 0xA703);
    sensor_write(t, 0x78, 0x990, 0xAB02);
    CHECK_EQ(sensor_read(t, 0x78, 0x990), 2);
    CHECK_EQ(sensor_read(t, 0x78, 0x98C), 0xA703);
    sensor_write(t, 0x78, 0x98C, 0x2703);
    CHECK_EQ(sensor_read(t, 0x78, 0x990), 512);
    CHECK_EQ(sensor_read(t, 0x7A, 0x3210), 0x01B0);
    w9(t, CAM, 2, 0);
    w9(t, CAM, 2, 0x22);
    CHECK_EQ(sensor_read(t, 0x78, 0x18), 0x4029);
    CHECK_EQ(sensor_read(t, 0x78, 0x0010), 0x0366);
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

TEST(camera_explicit_image_reaches_trimmed_mirrored_cam_dat)
{
    static const unsigned char ppm[] = "P6\n4 2\n255\n"
                                      "\x20\x20\x20\x30\x30\x30\x40\x40\x40\x50\x50\x50"
                                      "\xff\x00\x00\xff\x00\x00\x00\x00\xff\x00\x00\xff";
    char path[1024];
    int fd = t_mkstemp(path, sizeof path, "nds_camera_XXXXXX");
    CHECK(fd >= 0);
    CHECK_EQ(close(fd), 0);
    FILE *file = fopen(path, "wb");
    CHECK(file);
    CHECK_EQ(fwrite(ppm, 1, sizeof ppm - 1, file), sizeof ppm - 1);
    CHECK_EQ(fclose(file), 0);

    ndst *t = cameras();
    rl_nds_dsi_camera_image(t->m, path);
    sensor_write(t, 0x78, 0x18, 0x28);
    sensor_write(t, 0x78, 0x1A, 0x250);
    sensor_write(t, 0x78, 0x98C, 0x2703);
    sensor_write(t, 0x78, 0x990, 4);
    sensor_write(t, 0x78, 0x992, 2);
    sensor_write(t, 0x78, 0x98C, 0x2717);
    sensor_write(t, 0x78, 0x990, 0x25);
    w9(t, SOFS, 4, 0x10000);
    w9(t, EOFS, 4, 0x10002);
    w9(t, CTRL, 2, 0xC000);
    wait_cam(t, RL_NDS_TICK_HZ / 30 + 1000);
    uint32_t blue_yuv = r9(t, DATA, 4);
    uint32_t red_yuv = r9(t, DATA, 4);
    w9(t, CTRL, 2, 0);
    w9(t, CTRL, 2, 0xE000);
    wait_cam(t, RL_NDS_TICK_HZ / 30 + 1000);
    uint32_t blue_rgb = r9(t, DATA, 4);
    uint32_t red_rgb = r9(t, DATA, 4);
    CHECK_EQ(remove(path), 0);
    CHECK_EQ(blue_yuv, 0x6B1DFF1Du);
    CHECK_EQ(red_yuv, 0xFF4D554Du);
    CHECK_EQ(blue_rgb, 0xFC00FC00u);
    CHECK_EQ(red_rgb, 0x801F801Fu);
}

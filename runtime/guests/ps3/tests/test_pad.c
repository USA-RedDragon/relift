/**
 * @file test_pad.c
 * @brief cellPad (pad.c): the padData words for each mode, and GetData
 * through the import table with the input script holding buttons, giving
 * len 0 while nothing changes, and the cellSysutil callback slots.
 */
#include "pad.h"
#include "ps3.h"
#include "ppc.h"
#include "runner.h"

#include <relift/ports.h>

#include <string.h>

TEST(ps3_pad_data_words_follow_the_mode)
{
    rl_ps3_pad_state s = {.digital1 = 0x0088, .digital2 = 0x0041, .rx = 0x80, .ry = 0x7f, .lx = 0, .ly = 0xff};
    for (unsigned i = 0; i < 12; i++)
        s.press[i] = (uint16_t)(i * 20u);
    s.sensor[0] = 512;
    s.sensor[1] = 400;
    s.sensor[2] = 625;
    s.sensor[3] = 1023;
    uint16_t w[64];
    int32_t len = 0;
    rl_ps3_pad_encode(&s, 0, w, &len);
    CHECK_EQ(len, 8);
    CHECK_EQ(w[0], 0u);
    CHECK_EQ(w[1], 0x0074u);
    CHECK_EQ(w[2], 0x0088u);
    CHECK_EQ(w[3], 0x0041u);
    CHECK_EQ(w[4], 0x80u);
    CHECK_EQ(w[5], 0x7fu);
    CHECK_EQ(w[6], 0u);
    CHECK_EQ(w[7], 0xffu);
    for (unsigned i = 8; i < 64; i++)
        CHECK_EQ(w[i], 0u);
    rl_ps3_pad_encode(&s, 2, w, &len);
    CHECK_EQ(len, 20);
    CHECK_EQ(w[1], 0x007au);
    for (unsigned i = 0; i < 12; i++)
        CHECK_EQ(w[8 + i], i * 20u);
    CHECK_EQ(w[20], 0u);
    rl_ps3_pad_encode(&s, 6, w, &len);
    CHECK_EQ(len, 24);
    CHECK_EQ(w[1], 0x007cu);
    CHECK_EQ(w[20], 512u);
    CHECK_EQ(w[21], 400u);
    CHECK_EQ(w[22], 625u);
    CHECK_EQ(w[23], 1023u);
    CHECK_EQ(w[24], 0u);
}

static uint64_t call(rl_ctx *c, const char *name, uint32_t nid, uint64_t a, uint64_t b, uint64_t d)
{
    const char *got = NULL;
    uint64_t (*fn)(rl_ctx *) = rl_ps3_pad_import("sys_io", nid, &got);
    if (!fn || strcmp(got, name))
        return 0xdeadu;
    c->r[3] = a;
    c->r[4] = b;
    c->r[5] = d;
    return fn(c);
}

static uint16_t ld16(uint32_t a) { return (uint16_t)(rl_ps3_mem()[a] << 8 | rl_ps3_mem()[a + 1]); }

TEST(ps3_pad_get_data_reports_changes_from_the_input_script)
{
    static const rl_guest_desc guest = {.name = "ps3", .page_size = 0x1000, .address_bits = 32, .tick_hz = 79800000};
    CHECK_EQ(rl_core_init(&guest, rl_ppc_cpu()), 0);
    CHECK(rl_ps3_mem_init());
    CHECK(rl_ps3_map(0x40000, 0x1000));
    rl_ports_reset();
    rl_ports_script_reset();
    CHECK(rl_ports_set_script("1+100000:p1.cross,1+100000:p1.l2=0.75,1+100000:p1.lstick_y=1"));
    rl_ps3_pad_reset();
    rl_ctx c;
    memset(&c, 0, sizeof c);
    const uint32_t d = 0x40000, info = 0x40400;
    CHECK_EQ(call(&c, "cellPadGetData", 0x8b72cda1u, 0, d, 0), 0x80121104u);
    CHECK_EQ(call(&c, "cellPadInit", 0x1cf98800u, 8, 0, 0), 0x80121102u);
    CHECK_EQ(call(&c, "cellPadInit", 0x1cf98800u, 7, 0, 0), 0u);
    CHECK_EQ(call(&c, "cellPadInit", 0x1cf98800u, 7, 0, 0), 0x80121103u);
    CHECK_EQ(call(&c, "cellPadGetInfo", 0x3aaad464u, info, 0, 0), 0u);
    CHECK_EQ(rl_ps3_ld32(info), 7u);
    CHECK(rl_ps3_ld32(info + 4) >= 1u);
    CHECK_EQ(ld16(info + 12), 0x054Cu);
    CHECK_EQ(ld16(info + 12 + 254), 0x0268u);
    CHECK_EQ(rl_ps3_mem()[info + 12 + 508], 1u);
    CHECK_EQ(call(&c, "cellPadGetInfo2", 0xa703a51du, info, 0, 0), 0u);
    CHECK_EQ(rl_ps3_ld32(info + 12), 1u);
    CHECK_EQ(rl_ps3_ld32(info + 68), 0x17u);
    CHECK_EQ(rl_ps3_ld32(info + 96), 0u);
    CHECK_EQ(call(&c, "cellPadSetPressMode", 0xf83f8182u, 0, 1, 0), 0u);
    CHECK_EQ(call(&c, "cellPadInfoPressMode", 0x0e2dfaadu, 0, 0, 0), 1u);
    CHECK_EQ(call(&c, "cellPadInfoSensorMode", 0x78200559u, 0, 0, 0), 0u);
    CHECK_EQ(call(&c, "cellPadGetData", 0x8b72cda1u, 0, d, 0), 0u);
    CHECK_EQ(rl_ps3_ld32(d), 20u);
    CHECK_EQ(ld16(d + 4 + 2), 0x007au);
    CHECK_EQ(ld16(d + 4 + 4), 0u);
    CHECK_EQ(ld16(d + 4 + 6), 0x0041u);
    CHECK_EQ(ld16(d + 4 + 14), 0u);
    CHECK_EQ(ld16(d + 4 + 12), 0x80u);
    CHECK_EQ(ld16(d + 4 + 2 * 14), 255u);
    CHECK_EQ(ld16(d + 4 + 2 * 18), 191u);
    CHECK_EQ(call(&c, "cellPadGetData", 0x8b72cda1u, 0, d, 0), 0u);
    CHECK_EQ(rl_ps3_ld32(d), 0u);
    CHECK_EQ(ld16(d + 4 + 6), 0x0041u);
    CHECK_EQ(call(&c, "cellPadSetPressMode", 0xf83f8182u, 0, 0, 0), 0u);
    CHECK_EQ(call(&c, "cellPadGetData", 0x8b72cda1u, 0, d, 0), 0u);
    CHECK_EQ(rl_ps3_ld32(d), 8u);
    CHECK_EQ(call(&c, "cellPadClearBuf", 0x0d5f2c14u, 0, 0, 0), 0u);
    CHECK_EQ(call(&c, "cellPadGetData", 0x8b72cda1u, 0, d, 0), 0u);
    CHECK_EQ(rl_ps3_ld32(d), 0u);
    CHECK_EQ(call(&c, "cellPadGetData", 0x8b72cda1u, 7, d, 0), 0x80121102u);
    CHECK_EQ(call(&c, "cellPadGetCapabilityInfo", 0xdbf4c59cu, 0, info, 0), 0u);
    CHECK_EQ(rl_ps3_ld32(info), 0x17u);
    rl_ps3_st32(info, 0x00ff0000u);
    CHECK_EQ(call(&c, "cellPadSetActDirect", 0xf65544eeu, 0, info, 0), 0u);
    CHECK_EQ(call(&c, "cellPadEnd", 0x4d9b75d5u, 0, 0, 0), 0u);
    CHECK_EQ(call(&c, "cellPadEnd", 0x4d9b75d5u, 0, 0, 0), 0x80121104u);
    rl_ps3_pad_reset();
    rl_ports_script_reset();
    rl_ports_reset();
}

TEST(ps3_sysutil_callbacks_take_four_slots)
{
    rl_ctx c;
    memset(&c, 0, sizeof c);
    const char *name = NULL;
    uint64_t (*reg)(rl_ctx *) = rl_ps3_sysutil_import("cellSysutil", 0x9d98afa0u, &name);
    CHECK(reg && !strcmp(name, "cellSysutilRegisterCallback"));
    CHECK(rl_ps3_sysutil_import("sys_io", 0x9d98afa0u, NULL) == NULL);
    c.r[3] = 3;
    c.r[4] = 0x10000;
    CHECK_EQ(reg(&c), 0u);
    c.r[3] = 4;
    CHECK_EQ(reg(&c), 0x8002b101u);
    c.r[3] = 0;
    CHECK_EQ(rl_ps3_sysutil_import("cellSysutil", 0x189a74dau, NULL)(&c), 0u);
    CHECK_EQ(rl_ps3_sysutil_import("cellSysutil", 0x02ff3c1bu, NULL)(&c), 0u);
    rl_ps3_sysutil_reset();
}

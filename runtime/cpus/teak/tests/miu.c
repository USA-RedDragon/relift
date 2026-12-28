#include <relift/teak/dispatch.h>
#include <assert.h>
#include <string.h>

static uint64_t retire(rl_teak_cpu *c, uint8_t *data)
{
    (void)data;
    ++c->pc;
    ++c->regs[0];
    return 0;
}

static void cru_dispatch(void)
{
    static uint16_t program[0x5000a];
    const rl_teak_entry entries[] = {
        {0x50007, {0}, 1, retire}, {0x50008, {0}, 1, retire}, {0x50009, {0}, 1, retire},
    };
    const rl_teak_image image = {.entries = entries, .count = 3};
    rl_teak_cpu c = {.pc = 0x10007, .program = program, .program_words = 0x5000a};
    rl_teak_miu_reset(&c);
    c.regs[RL_TEAK_PRPAGE] = 1;
    rl_teak_data_write(&c, 0x8140, 7);
    rl_teak_data_write(&c, 0x8142, 0x8001);
    rl_teak_data_write(&c, 0x814c, 7);
    rl_teak_data_write(&c, 0x814e, 0x8005);
    rl_teak_data_write(&c, 0x817e, 0x4000);
    assert(!rl_teak_step(&c, &image));
    assert(!rl_teak_step(&c, &image));
    assert(rl_teak_data_read(&c, 0x817e) == 0x6600);
    assert(rl_teak_data_read(&c, 0x817e) == 0x4600);
    rl_teak_data_write(&c, 0x8140, 9);
    rl_teak_data_write(&c, 0x8142, 0x8005);
    rl_teak_data_write(&c, 0x814c, 9);
    const char *stop = rl_teak_step(&c, &image);
    assert(stop && !strcmp(stop, "teak.cru.multiple-matches"));
    assert(c.pc == 0x10009 && c.regs[0] == 2);
    assert(rl_teak_step(&c, &image) == stop);
    assert(c.pc == 0x10009 && c.regs[0] == 2);
}

static void ocem_zero(void)
{
    uint16_t program = 0;
    const rl_teak_entry entry = {0, {0}, 1, retire};
    const rl_teak_image image = {.entries = &entry, .count = 1};
    rl_teak_cpu c = {.program = &program, .program_words = 1};
    rl_teak_miu_reset(&c);
    rl_teak_data_write(&c, 0x8068, 0);
    rl_teak_data_write(&c, 0x806d, 0x80);
    const char *stop = rl_teak_step(&c, NULL);
    assert(stop && !strcmp(stop, "teak.ocem.program-break"));
    assert(!c.pc && !c.regs[0]);
    for (unsigned i = 0; i < 3; ++i) {
        program = i == 1;
        c = (rl_teak_cpu){.program = &program, .program_words = 1};
        rl_teak_miu_reset(&c);
        rl_teak_data_write(&c, 0x806d, 0x80u << i);
        rl_teak_data_write(&c, 0x8068 + i, 0);
        if (i == 2) rl_teak_data_write(&c, 0x806a, 1);
        stop = rl_teak_step(&c, &image);
        assert(stop && !strcmp(stop, "teak.ocem.program-break"));
        assert(!c.pc && !c.regs[0]);
    }
    c = (rl_teak_cpu){.program = &program, .program_words = 1};
    c.ocem[11] = 0x380;
    assert(!rl_teak_step(&c, &image));
    assert(c.pc == 1 && c.regs[0] == 1);
}

static void ocem_dispatch(void)
{
    static uint16_t program[0x50008];
    const rl_teak_entry entry = {0x50007, {0}, 1, retire};
    const rl_teak_image image = {.entries = &entry, .count = 1};
    rl_teak_cpu c = {.pc = 0x10007, .program = program, .program_words = 0x50008};
    uint16_t value = 1;
    assert(!rl_teak_mmio(&c, 0x63, true, &value));
    rl_teak_miu_reset(&c);
    c.regs[RL_TEAK_PRPAGE] = 1;
    assert(!rl_teak_mmio(&c, 0x6d, true, &value));
    assert(!rl_teak_mmio(&c, 0x61, false, &value));
    for (unsigned i = 0; i < 3; ++i) {
        assert(rl_teak_data_read(&c, 0x8062 + i * 2) == 0xffff);
        assert(rl_teak_data_read(&c, 0x8063 + i * 2) == 0xf03);
        assert(rl_teak_data_read(&c, 0x8068 + i) == 255);
        rl_teak_data_write(&c, 0x8062 + i * 2, 7);
        rl_teak_data_write(&c, 0x8063 + i * 2, i == 1 ? 0x101 : 1);
        rl_teak_data_write(&c, 0x8068 + i, 0xff02);
    }
    rl_teak_data_write(&c, 0x806d, 0x380);
    assert(!rl_teak_step(&c, &image));
    assert(rl_teak_data_read(&c, 0x8068) == 2);
    assert(rl_teak_data_read(&c, 0x8069) == 1);
    assert(rl_teak_data_read(&c, 0x806a) == 2);
    c.pc = 0x10007;
    const char *stop = rl_teak_step(&c, &image);
    assert(stop && !strcmp(stop, "teak.ocem.program-break"));
    assert(c.pc == 0x10007 && c.regs[0] == 1);
}

static void pmu_stalls(void)
{
    rl_teak_cpu c = {0};
    rl_teak_miu_reset(&c);
    rl_teak_data_write(&c, 0x8050, 0x1002);
    rl_teak_data_write(&c, 0x8056, 1);
    rl_teak_data_write(&c, 0x8086, 4);
    rl_teak_data_write(&c, 0x8054, 0x42);
    assert(c.stop && !strcmp(c.stop, "teak.mmio.unsupported") && !c.sio_ticks);
    c.stop = NULL;
    rl_teak_data_write(&c, 0x8086, 0);
    rl_teak_data_write(&c, 0x8054, 0x42);
    assert(!c.stop && c.sio_ticks);
    uint16_t bits = 4;
    assert(!rl_teak_mmio(&c, 0x86, true, &bits));
    assert(!rl_teak_data_read(&c, 0x8086));
    rl_teak_data_write(&c, 0x8090, 0x204);
    assert(!rl_teak_mmio(&c, 0x86, true, &bits));
    c.timers[0].count = 1;
    c.timers[0].config = 0x100;
    assert(!rl_teak_mmio(&c, 0x86, true, &bits));
    c.timers[0].config = 12;
    assert(!rl_teak_mmio(&c, 0x86, true, &bits));
    c.timers[0].count = 0;
    c.timers[0].config = 8;
    assert(rl_teak_mmio(&c, 0x86, true, &bits));
    rl_teak_timer_tick(&c.timers[0], &c.icu, 0, false);
    assert(c.timers[0].count == UINT32_MAX && rl_teak_data_read(&c, 0x8086) == 4);
    rl_teak_data_write(&c, 0x8086, 0);
    c.timers[0].count = 1;
    c.timers[0].config = 0;
    rl_teak_data_write(&c, 0x8086, 0x204);
    assert(rl_teak_data_read(&c, 0x8086) == 0x204);
    bits = 0;
    assert(!rl_teak_mmio(&c, 0x90, true, &bits));
    bits = 0x100;
    assert(!rl_teak_mmio(&c, 0x20, true, &bits));
    bits = 0x400;
    assert(!rl_teak_mmio(&c, 0x30, true, &bits));
    assert(rl_teak_data_read(&c, 0x8090) == 0x204 && !c.timers[0].config);
    rl_teak_data_write(&c, 0x8086, 0);
    c.timers[1].count = 2;
    bits = 0x300;
    assert(!rl_teak_mmio(&c, 0x86, true, &bits));
    bits = 0x100;
    assert(!rl_teak_mmio(&c, 0x86, true, &bits));
    assert(!c.stop);
}

static void pmu_dispatch(bool reload)
{
    uint16_t program[2] = {0};
    const rl_teak_entry entries[] = {{0, {0}, 1, retire}, {1, {0}, 1, retire}};
    const rl_teak_image image = {.entries = entries, .count = 2};
    rl_teak_cpu c = {.program = program, .program_words = 2};
    uint16_t value = 0;
    assert(!rl_teak_mmio(&c, 0x80, false, &value));
    rl_teak_miu_reset(&c);
    assert(rl_teak_data_read(&c, 0x8080) == 0xc00e);
    assert(rl_teak_data_read(&c, 0x8082) == 1);
    assert(rl_teak_data_read(&c, 0x8084) == 0x8000);
    assert(!rl_teak_mmio(&c, 0x84, true, &value));
    value = 0x8002;
    assert(!rl_teak_mmio(&c, 0x84, true, &value));
    rl_teak_data_write(&c, 0x8084, 0x8001);
    rl_teak_data_write(&c, 0x8080, 0x3456);
    for (unsigned i = 0xb0; i <= 0xbe; i += 2) {
        assert(!rl_teak_mmio(&c, i, true, &value));
        assert(rl_teak_data_read(&c, 0x8000 + i) == 0x3456);
    }
    value = 1;
    assert(!rl_teak_mmio(&c, 0x86, true, &value));
    assert(!rl_teak_mmio(&c, 0x9a, true, &value));
    rl_teak_data_write(&c, 0x8090, 0xffff);
    rl_teak_data_write(&c, 0x8092, 0xffff);
    rl_teak_data_write(&c, 0x8096, 0xffff);
    rl_teak_data_write(&c, 0x8098, 0xffff);
    rl_teak_data_write(&c, 0x80a8, 0xffff);
    assert(rl_teak_data_read(&c, 0x8090) == 0x6bf);
    assert(rl_teak_data_read(&c, 0x8092) == 0x5bf);
    assert(rl_teak_data_read(&c, 0x8096) == 2);
    assert(rl_teak_data_read(&c, 0x8098) == 0x302);
    assert(rl_teak_data_read(&c, 0x80a8) == 3);
    rl_teak_timers_divided(c.timers);
    c.timers[0].count = reload ? 0 : 1;
    c.timers[1].count = 2;
    uint16_t payload = 3;
    c.data = &payload;
    c.data_words = 1;
    rl_teak_data_write(&c, 0x8050, 0x1002);
    rl_teak_data_write(&c, 0x8056, 1);
    rl_teak_data_write(&c, 0x8054, rl_teak_data_read(&c, 0));
    assert(c.sio_ticks == 4);
    if (reload) {
        rl_teak_data_write(&c, 0x8020, 5);
        value = 0x204;
        assert(!rl_teak_mmio(&c, 0x86, true, &value));
        rl_teak_data_write(&c, 0x8024, 1);
    }
    rl_teak_data_write(&c, 0x8086, 0x204);
    assert(!c.stop && rl_teak_data_read(&c, 0x8086) == 0x204);
    if (reload) {
        value = 0;
        assert(!rl_teak_mmio(&c, 0x24, true, &value));
        for (unsigned i = 0; i < 3; ++i) {
            c.pc = 0;
            assert(!rl_teak_step(&c, &image));
            assert(c.timers[0].count == (i != 0));
            assert(rl_teak_data_read(&c, 0x8086) == 0x204 && c.sio_ticks == 4);
        }
    }
    assert(!rl_teak_data_read(&c, 0x8058) && !c.stop);
    assert(!rl_teak_step(&c, &image));
    assert(!rl_teak_data_read(&c, 0x8086));
    assert(c.timers[1].count == 2 && c.sio_ticks == 4);
    for (unsigned i = 0; i < 4; ++i) {
        assert(!rl_teak_data_read(&c, 0x8058));
        c.pc = 1;
        assert(!rl_teak_step(&c, &image));
        if (!i) assert(c.timers[1].count == 1 && c.sio_ticks == 3);
    }
    assert(rl_teak_data_read(&c, 0x8058) == 1);
    assert(!rl_teak_data_read(&c, 0x8058) && c.sio_unread && !c.stop);
    assert(rl_teak_data_read(&c, 0) == 3);
}

static void jam_glue(void)
{
    rl_teak_cpu c = {0};
    uint16_t value = 1;
    assert(!rl_teak_mmio(&c, 4, true, &value));
    rl_teak_miu_reset(&c);
    assert(!rl_teak_mmio(&c, 6, false, &value));
    assert(!rl_teak_mmio(&c, 0x10, true, &value));
    assert(!rl_teak_mmio(&c, 0x1a, true, &value));
    assert(!rl_teak_data_read(&c, 0x8016));
    assert(rl_teak_data_read(&c, 0x801a) == 0xc902);
    assert(!rl_teak_data_read(&c, 0x801c) && !rl_teak_data_read(&c, 0x801e));
    rl_teak_data_write(&c, 0x8004, 0xffff);
    assert(rl_teak_data_read(&c, 0x8004) == 0x87ff);
    rl_teak_data_write(&c, 0x8012, 0xffff);
    rl_teak_data_write(&c, 0x8014, 0x4321);
    assert(rl_teak_data_read(&c, 0x8012) == 3);
    assert(rl_teak_data_read(&c, 0x8014) == 0x4321);
    assert(rl_teak_send(&c, 0, 42));
    for (unsigned i = 0; i < 16; i += 2) {
        if (i == 4 || i == 6) continue;
        assert(rl_teak_data_read(&c, 0x8000 + i) == 0x100);
        assert(!rl_teak_mmio(&c, i, true, &value));
    }
    for (unsigned i = 0; i < 65536; ++i) {
        unsigned expected = i & 0xbdef;
        for (unsigned j = 0; j < 15; j += 5) {
            for (unsigned bit = 0; bit < 4; ++bit) {
                if (i & (1u << (j + bit))) expected ^= 1u << (j + 4);
            }
        }
        rl_teak_data_write(&c, 0x8018, (uint16_t)i);
        assert(rl_teak_data_read(&c, 0x8018) == expected);
    }
    assert(!c.stop);
}

int main(void)
{
    jam_glue();
    pmu_stalls();
    pmu_dispatch(false);
    pmu_dispatch(true);
    ocem_zero();
    ocem_dispatch();
    cru_dispatch();
    rl_teak_cpu c = {0};
    uint16_t value = 0;
    assert(!rl_teak_mmio(&c, 0x118, false, &value));
    assert(!rl_teak_mmio(&c, 0x10c, false, &value));
    assert(!rl_teak_mmio(&c, 0x140, true, &value));
    assert(!rl_teak_mmio(&c, 0x50, true, &value));
    rl_teak_miu_reset(&c);
    rl_teak_icu_reset_sampled(&c.icu);
    assert(rl_teak_data_read(&c, 0x8050) == 0x7000);
    for (unsigned i = 0x5a; i <= 0x5e; i += 2) {
        assert(!rl_teak_mmio(&c, i, true, &value));
        assert(rl_teak_data_read(&c, 0x8000 + i) == 0x7000);
    }
    rl_teak_data_write(&c, 0x8050, 0xffff);
    rl_teak_data_write(&c, 0x8052, 0xffff);
    rl_teak_data_write(&c, 0x8056, 0xffff);
    assert(rl_teak_data_read(&c, 0x8050) == 0xf03f);
    assert(rl_teak_data_read(&c, 0x8052) == 0x7f7f);
    assert(rl_teak_data_read(&c, 0x8056) == 1);
    assert(!rl_teak_mmio(&c, 0x54, true, &value));
    assert(!rl_teak_mmio(&c, 0x54, false, &value));
    rl_teak_data_write(&c, 0x8050, 0xf002);
    rl_teak_data_write(&c, 0x8052, 0x0203);
    for (unsigned n = 0; n < 2; ++n) {
        rl_teak_data_write(&c, 0x8054, 0x42);
        assert(!rl_teak_mmio(&c, 0x54, true, &value));
        for (unsigned i = 0; i < 107; ++i) rl_teak_sio_tick(&c);
        assert(!rl_teak_data_read(&c, 0x8058));
        rl_teak_sio_tick(&c);
        assert(c.icu.request & 0x2000);
        rl_teak_data_write(&c, 0x8202, 0x2000);
        assert(!(c.icu.request & 0x2000));
        assert(rl_teak_data_read(&c, 0x805e) == 0xf002);
        assert(rl_teak_data_read(&c, 0x8058) == 1 + 2 * n);
        assert(!rl_teak_data_read(&c, 0x8058));
        assert(!rl_teak_mmio(&c, 0x54, true, &value));
        for (unsigned i = 0; i < 3; ++i) rl_teak_sio_tick(&c);
    }
    rl_teak_data_write(&c, 0x8144, 7);
    rl_teak_data_write(&c, 0x8146, 0xffff);
    assert(rl_teak_data_read(&c, 0x8146) == 0x803f);
    assert(rl_teak_cru_fetch(&c, 0x3f0007));
    assert(!rl_teak_data_read(&c, 0x817e));
    rl_teak_data_write(&c, 0x817e, 0x7e00);
    assert(rl_teak_cru_fetch(&c, 7));
    assert(rl_teak_data_read(&c, 0x817e) == 0x4000);
    assert(rl_teak_cru_fetch(&c, 0x3f0007));
    assert(rl_teak_data_read(&c, 0x817e) == 0x6200);
    assert(rl_teak_data_read(&c, 0x817e) == 0x4200);
    rl_teak_data_write(&c, 0x8140, 7);
    rl_teak_data_write(&c, 0x8142, 0x803f);
    assert(!rl_teak_cru_fetch(&c, 0x3f0007));
    assert(rl_teak_data_read(&c, 0x817e) == 0x4200);
    assert(rl_teak_data_read(&c, 0x8100) == 0xffff);
    assert(rl_teak_data_read(&c, 0x8102) == 0xfff);
    assert(rl_teak_data_read(&c, 0x810c) == 0x14);
    for (unsigned i = 0x8114; i <= 0x8118; i += 2) {
        assert(rl_teak_data_read(&c, i) == 0x1e20);
        rl_teak_data_write(&c, i, 0xffff);
        assert(rl_teak_data_read(&c, i) == 0x403f);
        rl_teak_data_write(&c, i, 0);
        assert(rl_teak_data_read(&c, i) == 0x100);
    }
    rl_teak_data_write(&c, 0x8110, 0x1201);
    assert(rl_teak_data_read(&c, 0x8110) == 1);
    rl_teak_data_write(&c, 0x811a, 0x42);
    assert(rl_teak_data_read(&c, 0x813e) == 0x44);
    assert(!rl_teak_mmio(&c, 0x13e, true, &value));
    value = 0x41;
    assert(!rl_teak_mmio(&c, 0x11c, true, &value));
    rl_teak_data_write(&c, 0x811e, 0x93ff);
    assert(rl_teak_data_read(&c, 0x911e) == 0x9000);
    assert(!c.stop);
    return 0;
}

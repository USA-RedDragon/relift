#include <relift/teak/dispatch.h>
#include <assert.h>
#include <string.h>

static bool transfer(void *opaque, bool write, uint32_t addr, unsigned width, uint32_t *value)
{
    uint8_t *bytes = opaque;
    if (addr >= 64 || width > 64 - addr || (addr & (width - 1))) return false;
    if (!write) *value = 0;
    for (unsigned i = 0; i < width; ++i) {
        if (write) bytes[addr + i] = (uint8_t)(*value >> (8 * i));
        else *value |= (uint32_t)bytes[addr + i] << (8 * i);
    }
    return true;
}

static void writer(rl_teak_cpu *c, uint16_t addr, uint16_t value)
{
    rl_teak_data_write(c, addr + 0x8000, value);
    assert(!c->stop);
}

static void boundary_irq(unsigned words, unsigned mask, bool irq)
{
    uint16_t data[8] = {1};
    rl_teak_cpu c = {.data = data, .data_words = words, .dma = {.channel_status = true}};
    for (unsigned axis = 0; axis < 3; ++axis) {
        writer(&c, 0x1c8 + 2 * axis, 2);
        writer(&c, 0x1d0 + 4 * axis, 1);
    }
    rl_teak_data_write(&c, 0x81de, 0x40c0 | mask);
    assert(c.stop && !strcmp(c.stop, "teak.dma.range"));
    assert(data[words - 1] == 1 && !data[words]);
    assert(c.icu.request == (irq ? 0x8000 : 0));
}

int main(void)
{
    boundary_irq(1, 1, false);
    boundary_irq(2, 1, true);
    boundary_irq(2, 2, false);
    boundary_irq(4, 2, true);
    boundary_irq(4, 4, false);
    uint16_t data[64] = {0x1122, 0x3344, 0x5566, 0x7788};
    uint8_t bytes[64] = {0};
    rl_teak_cpu c = {.data = data, .data_words = 64, .dma = {.bus = transfer, .opaque = bytes}};
    uint16_t value = 0;
    assert(!rl_teak_mmio(&c, 0x186, true, &value));
    assert(!rl_teak_mmio(&c, 0x18c, false, &value));
    value = 0x25;
    assert(!rl_teak_mmio(&c, 0xe2, true, &value));
    value = 0x200;
    assert(!rl_teak_mmio(&c, 0xe4, true, &value));
    assert(!rl_teak_mmio(&c, 0xfa, false, &value));
    c.dma.channel_status = true;
    writer(&c, 0xf4, 0xffff);
    writer(&c, 0xfa, 0x4321);
    writer(&c, 0xfe, 0x1234);
    assert(rl_teak_data_read(&c, 0x80f4) == 0xfc00);
    assert(rl_teak_data_read(&c, 0x80fc) == 0x4321);
    assert(rl_teak_data_read(&c, 0x80fe) == 0x1234);
    writer(&c, 0xfc, 0xabcd);
    assert(rl_teak_data_read(&c, 0x80fa) == 0xabcd);
    assert(!rl_teak_mmio(&c, 0xf6, false, &value));
    for (unsigned i = 0xe2; i <= 0xee; i += 6) {
        writer(&c, i, 0x25);
        writer(&c, i + 2, 0x200);
        writer(&c, i + 4, 0xff00);
        assert(rl_teak_data_read(&c, 0x8000 + i) == 0x25);
        assert(rl_teak_data_read(&c, 0x8002 + i) == 0x200);
        assert(!rl_teak_data_read(&c, 0x8004 + i));
    }
    writer(&c, 0x1be, 3);
    writer(&c, 0x184, 8);
    writer(&c, 0x1cc, 0);
    assert(rl_teak_data_read(&c, 0x81cc) == 1);
    writer(&c, 0x186, 8);
    writer(&c, 0x1de, 0x40c4);
    assert(!c.icu.request && rl_teak_data_read(&c, 0x8184) == 8);
    writer(&c, 0x1de, 0x8000);
    writer(&c, 0x186, 0);
    assert(!c.icu.request && !rl_teak_data_read(&c, 0x8184));
    writer(&c, 0x1c4, 8);
    writer(&c, 0x1c8, 2);
    writer(&c, 0x1ca, 2);
    writer(&c, 0x1ce, 1);
    writer(&c, 0x1d0, 1);
    writer(&c, 0x1d2, 1);
    writer(&c, 0x1d4, 3);
    writer(&c, 0x186, 8);
    writer(&c, 0x1de, 0x40c4);
    assert(!data[8] && !c.icu.request);
    writer(&c, 0x1be, 1);
    writer(&c, 0x186, 0);
    assert(rl_teak_data_read(&c, 0x81be) == 1);
    assert(!rl_teak_data_read(&c, 0x81e2));
    writer(&c, 0x1be, 3);
    assert(data[8] == 0x1122 && data[9] == 0x3344 && data[12] == 0x5566 && data[13] == 0x7788);
    assert(c.icu.request == 0x8000);
    assert(!rl_teak_data_read(&c, 0x8184));
    for (unsigned off = 0x8188; off <= 0x818c; off += 2) assert(rl_teak_data_read(&c, off) == 8);
    assert(rl_teak_data_read(&c, 0x81e2) == 8);
    assert(rl_teak_data_read(&c, 0x8196) == 8);
    writer(&c, 0x202, 0x8000);
    writer(&c, 0x1be, 0);
    assert(!rl_teak_data_read(&c, 0x81c4));
    writer(&c, 0x1be, 3);
    writer(&c, 0xe2, 0x12);
    writer(&c, 0xe4, 0x100);
    writer(&c, 0xe6, 8);
    writer(&c, 0x1da, 0x70);
    {
        rl_teak_cpu probe = c;
        writer(&probe, 0x1ca, 1);
        writer(&probe, 0x1c8, 1);
        rl_teak_data_write(&probe, 0x81de, 0x40c0);
        assert(probe.stop && !strcmp(probe.stop, "teak.dma.partial-burst"));
        assert(!probe.icu.request && !probe.dma.ports[0].used);
        assert(data[8] == 0x1122 && !bytes[8] && !bytes[9]);
    }
    writer(&c, 0x1de, 0x40c4);
    assert(!memcmp(bytes + 8, "\x22\x11\x44\x33\x66\x55\x88\x77", 8));
    assert(c.icu.request == 0x8000 && !c.dma.ports[0].used);
    writer(&c, 0xe4, 0);
    {
        rl_teak_cpu probe = c;
        writer(&probe, 0x202, 0x8000);
        writer(&probe, 0x1ca, 1);
        writer(&probe, 0x1c8, 1);
        writer(&probe, 0x1c0, 8);
        writer(&probe, 0x1c4, 24);
        writer(&probe, 0x1da, 7);
        rl_teak_cpu boundary = probe;
        writer(&probe, 0x1de, 0x40c4);
        assert(data[24] == 0x1122 && probe.icu.request == 0x8000 && probe.dma.ports[0].used == 3);
        assert(rl_teak_data_read(&probe, 0x80e0) == 4);
        writer(&probe, 0x202, 0x8000);
        writer(&probe, 0x1c4, 25);
        rl_teak_cpu jump = probe;
        writer(&jump, 0x1c0, 12);
        rl_teak_data_write(&jump, 0x81de, 0x40c0);
        assert(jump.stop && !strcmp(jump.stop, "teak.dma.prefetch-discontinuity"));
        assert(!data[25] && !jump.icu.request && jump.dma.ports[0].used == 3);
        writer(&probe, 0x1c0, 10);
        for (unsigned axis = 0; axis < 3; ++axis) {
            rl_teak_cpu stride = probe;
            writer(&stride, 0x1c8 + 2 * axis, 2);
            writer(&stride, 0x1ce + 4 * axis, 4);
            rl_teak_data_write(&stride, 0x81de, 0x40c0);
            assert(stride.stop && !strcmp(stride.stop, "teak.dma.prefetch-discontinuity"));
            assert(!data[25] && !stride.icu.request && stride.dma.ports[0].used == 3);
        }
        bytes[10] = 0;
        writer(&probe, 0x1de, 0x40c4);
        assert(data[25] == 0x3344 && probe.icu.request == 0x8000 && probe.dma.ports[0].used == 2);
        bytes[10] = 0x44;
        writer(&boundary, 0x1c0, 62);
        rl_teak_data_write(&boundary, 0x81de, 0x40c0);
        assert(boundary.stop && !strcmp(boundary.stop, "teak.dma.prefetch-fault"));
        assert(data[24] == 0x1122 && !boundary.icu.request && !boundary.dma.ports[0].used);
    }
    writer(&c, 0xe2, 0x20);
    writer(&c, 0x1c0, 8);
    writer(&c, 0x1c4, 21);
    writer(&c, 0x1ca, 1);
    writer(&c, 0x1da, 0x407);
    writer(&c, 0x1de, 0x40c4);
    assert(data[20] == 0x1122 && data[21] == 0x3344);
    writer(&c, 0x202, 0x8000);
    writer(&c, 0x1c0, 64);
    rl_teak_data_write(&c, 0x81de, 0x40c0);
    assert(c.stop && !strcmp(c.stop, "teak.dma.external") && !c.icu.request);
    c.stop = NULL;
    rl_teak_data_write(&c, 0x81be, 8);
    assert(c.stop && !strcmp(c.stop, "teak.mmio.unsupported"));
    return 0;
}

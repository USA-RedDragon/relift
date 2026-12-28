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

int main(void)
{
    uint16_t data[64] = {0x1122, 0x3344, 0x5566, 0x7788};
    uint8_t bytes[64] = {0};
    rl_teak_cpu c = {.data = data, .data_words = 64, .dma = {.bus = transfer, .opaque = bytes}};
    writer(&c, 0x1be, 3);
    writer(&c, 0x184, 8);
    writer(&c, 0x1c4, 8);
    writer(&c, 0x1c8, 2);
    writer(&c, 0x1ca, 2);
    writer(&c, 0x1ce, 1);
    writer(&c, 0x1d0, 1);
    writer(&c, 0x1d2, 1);
    writer(&c, 0x1d4, 3);
    writer(&c, 0x1de, 0x40c0);
    assert(data[8] == 0x1122 && data[9] == 0x3344 && data[12] == 0x5566 && data[13] == 0x7788);
    assert(c.icu.request == 0x8000);
    writer(&c, 0x202, 0x8000);
    writer(&c, 0x1be, 0);
    assert(!rl_teak_data_read(&c, 0x81c4));
    writer(&c, 0x1be, 3);
    writer(&c, 0xe2, 0x12);
    writer(&c, 0xe4, 0x100);
    writer(&c, 0xe6, 8);
    writer(&c, 0x1da, 0x70);
    for (unsigned read = 0; read < 2; ++read) {
        rl_teak_cpu probe = c;
        writer(&probe, 0x1ca, 1);
        writer(&probe, 0x1c8, 1);
        if (read) {
            writer(&probe, 0xe4, 0);
            writer(&probe, 0x1da, 7);
        }
        rl_teak_data_write(&probe, 0x81de, 0x40c0);
        assert(probe.stop && !strcmp(probe.stop, "teak.dma.partial-burst"));
        assert(!probe.icu.request && !probe.dma.ports[0].used);
        assert(data[8] == 0x1122 && !bytes[8] && !bytes[9]);
    }
    writer(&c, 0x1de, 0x40c0);
    assert(!memcmp(bytes + 8, "\x22\x11\x44\x33\x66\x55\x88\x77", 8));
    assert(c.icu.request == 0x8000 && !c.dma.ports[0].used);
    writer(&c, 0xe4, 0);
    writer(&c, 0xe2, 0x20);
    writer(&c, 0x1c0, 8);
    writer(&c, 0x1c4, 21);
    writer(&c, 0x1ca, 1);
    writer(&c, 0x1da, 0x407);
    writer(&c, 0x1de, 0x40c0);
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

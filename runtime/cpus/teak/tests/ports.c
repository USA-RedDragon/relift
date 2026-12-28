#include <relift/teak/apbp.h>
#include <relift/teak/btdmp.h>
#include <assert.h>

static void mailbox(void)
{
    rl_teak_apbp p = {0};
    uint16_t v = 0;
    assert(!rl_teak_mailbox_send(&p.to_dsp, 3, 1));
    assert(!rl_teak_mailbox_recv(&p.to_host, 0, &v));
    for (unsigned i = 0; i < 3; ++i) {
        assert(rl_teak_mailbox_send(&p.to_dsp, i, 10 + i));
        assert(!rl_teak_mailbox_send(&p.to_dsp, i, 1));
        v = 100 + i;
        assert(rl_teak_apbp_mmio(&p, i * 4, true, &v));
    }
    assert(rl_teak_apbp_mmio(&p, 0x16, false, &v) && v == 0x31e0);
    assert(rl_teak_apbp_mmio(&p, 0x18, false, &v) && v == 0xfc00);
    for (unsigned i = 0; i < 3; ++i) {
        assert(rl_teak_apbp_mmio(&p, i * 4, false, &v) && v == 100 + i);
        assert(rl_teak_mailbox_recv(&p.to_host, i, &v) && v == 100 + i);
        assert(rl_teak_apbp_mmio(&p, i * 4 + 2, false, &v) && v == 10 + i);
    }
    v = 4;
    assert(rl_teak_apbp_mmio(&p, 0xe, true, &v));
    assert(!rl_teak_mailbox_signal(&p.to_dsp, 4));
    assert(rl_teak_mailbox_signal(&p.to_dsp, 2));
    assert(rl_teak_apbp_mmio(&p, 0x16, false, &v) && v == 0x200);
    v = 2;
    assert(rl_teak_apbp_mmio(&p, 0x10, true, &v));
    assert(rl_teak_apbp_mmio(&p, 0x12, false, &v) && v == 4);
    assert(rl_teak_apbp_mmio(&p, 0x16, false, &v) && !v);
    assert(!rl_teak_apbp_mmio(&p, 0x11, true, &v));
}

static void stereo(void)
{
    rl_teak_btdmp tx = {0};
    uint16_t v;
    int16_t pair[2];
    assert(rl_teak_btdmp_read(&tx, 0x42, &v) && v == 16);
    for (unsigned i = 0; i < 16; ++i)
        assert(rl_teak_btdmp_write(&tx, 0x46, 0xfff0 + i));
    assert(!rl_teak_btdmp_write(&tx, 0x46, 5));
    assert(rl_teak_btdmp_read(&tx, 0x42, &v) && v == 8);
    assert(!rl_teak_btdmp_pop(&tx, pair));
    assert(rl_teak_btdmp_write(&tx, 0x3e, 1));
    for (int i = -16; i < 0; i += 2) {
        assert(rl_teak_btdmp_pop(&tx, pair));
        assert(pair[0] == i && pair[1] == i + 1);
    }
    assert(!rl_teak_btdmp_pop(&tx, pair));
    assert(rl_teak_btdmp_write(&tx, 0x46, 42));
    assert(!rl_teak_btdmp_pop(&tx, pair));
    assert(rl_teak_btdmp_write(&tx, 0x4a, 1));
    assert(rl_teak_btdmp_read(&tx, 0x42, &v) && v == 16);
    assert(!rl_teak_btdmp_write(&tx, 0, 1));
}

int main(void)
{
    mailbox();
    stereo();
    rl_teak_btdmp tx[2] = {0}, rx[2] = {0};
    uint16_t v = 0;
    assert(!rl_teak_btdmp_port(tx, rx, 0x40, false, &v));
    rl_teak_btdmp_external(tx, rx);
    for (unsigned i = 0; i < 2; ++i) {
        assert(rl_teak_btdmp_port(tx + i, rx + i, 8, false, &v) && v == 0x1fff);
        v = 0xffff;
        assert(rl_teak_btdmp_port(tx + i, rx + i, 2, true, &v));
        assert(rl_teak_btdmp_port(tx + i, rx + i, 2, false, &v) && v == 0x7fe7);
        assert(rl_teak_btdmp_port(tx + i, rx + i, 0x22, false, &v) && v == 0);
        assert(!rl_teak_btdmp_port(tx + i, rx + i, 0x44, false, &v));
        assert(!rl_teak_btdmp_port(tx + i, rx + i, 0x44, true, &v));
        assert(rl_teak_btdmp_port(tx + i, rx + i, 0x40, false, &v) && v == 16);
        for (unsigned j = 0; j < 16; ++j) assert(rl_teak_btdmp_write(rx + i, 0x46, j + 7));
        assert(rl_teak_btdmp_port(tx + i, rx + i, 0x40, false, &v) && v == 8);
        assert(rl_teak_btdmp_port(tx + i, rx + i, 0x44, false, &v) && v == 7);
        assert(rl_teak_btdmp_port(tx + i, rx + i, 0x44, false, &v) && v == 8);
        v = 7;
        assert(rl_teak_btdmp_port(tx + i, rx + i, 0x48, true, &v));
        assert(rl_teak_btdmp_port(tx + i, rx + i, 0x48, false, &v) && v == 3);
        assert(rl_teak_btdmp_port(tx + i, rx + i, 0x40, false, &v) && v == 16);
    }
    return 0;
}

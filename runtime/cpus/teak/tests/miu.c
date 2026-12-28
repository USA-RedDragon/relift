#include <relift/teak/dispatch.h>
#include <assert.h>

int main(void)
{
    rl_teak_cpu c = {0};
    uint16_t value = 0;
    assert(!rl_teak_mmio(&c, 0x118, false, &value));
    assert(!rl_teak_mmio(&c, 0x10c, false, &value));
    assert(!rl_teak_mmio(&c, 0x140, true, &value));
    rl_teak_miu_reset(&c);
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

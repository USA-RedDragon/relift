/* Test device: increment a nonstandard three-byte save on the guest's single byte. */
#include "slot1.h"
#include <stdio.h>

static uint8_t image[] = {0xc1, 0, 0xc3};

static void chip_select(void *opaque, bool asserted, uint64_t tick)
{
    (void)opaque;
    (void)asserted;
    (void)tick;
}

static uint8_t transfer(void *opaque, uint8_t tx, uint64_t tick)
{
    fprintf(stderr, "slot1: tx=%u count=%u\n", (unsigned)tx, (unsigned)image[1]);
    if (tx == 0x55) {
        image[1]++;
        rl_nds_slot1_dirty(opaque, tick);
    }
    return 0xff;
}

int rl_nds_slot1_init(rl_nds *m)
{
    const rl_nds_slot1_device device = {
        .opaque = m,
        .select = chip_select,
        .transfer = transfer,
        .save_data = image,
        .save_size = sizeof image,
    };
    return rl_nds_slot1_install(m, &device);
}

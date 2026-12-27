#include "md_z80.h"
#include "z80.h"

static RL_LIFTED(upload)
{
    md_z80_check(c, 0, 0xff, 0x42);
    md_z80_write(c, mem, 1, 1, md_z80_read(c, mem, 0, 1) + 1);
    for (;;) {
        c->time.budget -= 8;
        if (rl_sync(c, mem, 0))
            return RL_PENDING;
    }
}

static const rl_fn_entry fns[] = {{0, 1, 0, upload}};
const rl_unit md_test_z80 = {.abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .fn_count = 1, .fns = fns, .name = "sound"};

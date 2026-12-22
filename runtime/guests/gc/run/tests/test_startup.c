#include "runner.h"
#include "gcmain.h"
#include "ppc.h"
#include "crash.h"
#include <stdlib.h>

#if defined(__linux__)
static bool fail_ios, machine_visible;
bool __real_rl_wii_ios_init(rl_gc *m);
bool __wrap_rl_wii_ios_init(rl_gc *m);
bool __wrap_rl_wii_ios_init(rl_gc *m)
{
    if (fail_ios) {
        machine_visible = rl_gc_run_machine() != NULL;
        fail_ios = false;
        return false;
    }
    return __real_rl_wii_ios_init(m);
}

static uint64_t exit_guest(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    return rl_pend_exit_process(c, 23);
}

TEST(gc_start_can_retry_after_ios_failure)
{
    CHECK_EQ(setenv("RELIFT_GC_NO_GPU", "1", 1), 0);
    const uint64_t pc = 0x80010000u;
    const rl_fn_entry entry = {pc, 4, 0, exit_guest};
    const rl_fn_info info = {pc, pc, 4, 0, exit_guest, "entry", "entry"};
    const rl_fn_map map = {RL_FN_MAP_VERSION, 1, &info, "main", "main", pc, NULL, NULL};
    const rl_fn_map *maps[] = {&map};
    const rl_unit unit = {.abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .image_id = {1},
                          .fn_count = 1, .fns = &entry, .maps = maps, .map_count = 1};
    const rl_unit *units[] = {&unit};
    uint8_t dol[260] = {[2] = 1, [0x48] = 0x80, [0x49] = 1, [0x93] = 4, [0xe0] = 0x80, [0xe1] = 1};
    rl_gc_program p = {.units = units, .unit_count = 1, .dol = dol, .dol_len = sizeof dol, .model = RL_GC_WII};
    fail_ios = true;
    CHECK_EQ(rl_gc_main(&p, 0, NULL), 1);
    CHECK(!fail_ios && !machine_visible && !rl_gc_run_machine());
    rl_fn_hit hit;
    CHECK(!rl_dispatch_find(pc) && !rl_dispatch_image() && !rl_fn_find_guest(pc, &hit));
    CHECK_EQ(rl_dispatch_set(pc, exit_guest), -1);
    CHECK_EQ(rl_gc_main(&p, 0, NULL), 23);
    CHECK(rl_dispatch_find(pc) == exit_guest && rl_dispatch_image() && rl_fn_find_guest(pc, &hit));
}
#endif

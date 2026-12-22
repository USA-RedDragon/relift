#include "runner.h"
#include "ps1run.h"
#include "crash.h"

#if defined(__linux__)
static bool fail_attach;
int __real_rl_sched_attach(rl_sched_cpu *, struct rl_thread *);
int __wrap_rl_sched_attach(rl_sched_cpu *, struct rl_thread *);
int __wrap_rl_sched_attach(rl_sched_cpu *k, struct rl_thread *t)
{
    if (fail_attach) {
        fail_attach = false;
        return -1;
    }
    return __real_rl_sched_attach(k, t);
}

static uint64_t entry(rl_ctx *c, uint8_t *mem)
{
    (void)c;
    (void)mem;
    return RL_OK;
}

TEST(ps1_start_can_retry_after_scheduler_failure)
{
    static const rl_guest_desc guest = {.name = "ps1", .page_size = 4096, .address_bits = 32, .tick_hz = 33868800};
    CHECK_EQ(rl_core_init(&guest, rl_r3000a_cpu()), 0);
    const uint32_t pc = 0x80010000;
    const rl_ps1_exe x = {.pc = pc};
    const rl_fn_entry fn = {pc, 4, 0, entry};
    const rl_fn_info info = {pc, pc, 4, 0, entry, "entry", "entry"};
    const rl_fn_map map = {RL_FN_MAP_VERSION, 1, &info, "main", "main", pc, NULL, NULL};
    const rl_fn_map *maps[] = {&map};
    const rl_unit unit = {.abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .image_id = {7},
                          .fn_count = 1, .fns = &fn, .maps = maps, .map_count = 1};
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    rl_ps1_run r;
    fail_attach = true;
    CHECK_EQ(rl_ps1_run_unit(&r, m, &x, &unit), -1);
    CHECK(!fail_attach && !rl_ps1_run_current());
    rl_fn_hit hit;
    CHECK(!rl_dispatch_find(pc) && !rl_dispatch_image() && !rl_fn_find_guest(pc, &hit));
    CHECK_EQ(rl_dispatch_set(pc, entry), -1);
    CHECK_EQ(rl_ps1_run_unit(&r, m, &x, &unit), 0);
    CHECK(rl_dispatch_find(pc) == entry && rl_dispatch_image() && rl_fn_find_guest(pc, &hit));
    CHECK_EQ(rl_ps1_run_start(&r), RL_OK);
    rl_ps1_run_free(&r);
    rl_ps1_destroy(m);
}
#endif

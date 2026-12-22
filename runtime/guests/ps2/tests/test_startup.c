#include "runner.h"
#include "ps2.h"

static bool fail_thread;
struct rl_thread *__real_rl_thread_alloc(void);
struct rl_thread *__wrap_rl_thread_alloc(void);
struct rl_thread *__wrap_rl_thread_alloc(void)
{
    if (fail_thread) {
        fail_thread = false;
        return NULL;
    }
    return __real_rl_thread_alloc();
}

static uint64_t entry(rl_ctx *c, uint8_t *mem)
{
    (void)c;
    (void)mem;
    return RL_OK;
}

TEST(ps2_start_can_retry_after_thread_failure)
{
    static const rl_guest_desc guest = {.name = "ps2", .page_size = 4096, .address_bits = 32, .tick_hz = 294912000};
    CHECK_EQ(rl_core_init(&guest, rl_r5900_cpu()), 0);
    const rl_fn_entry fn = {0x100000, 4, 0, entry};
    const rl_unit unit = {.abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .image_id = {7},
                          .fn_count = 1, .fns = &fn};
    rl_ee *m = rl_ee_create();
    CHECK(m);
    fail_thread = true;
    CHECK_EQ(rl_ee_run_unit(m, 0x100000, &unit), RL_PENDING);
    CHECK(!fail_thread && !rl_ee_current());
    CHECK(!rl_dispatch_find(0x100000) && !rl_dispatch_image());
    CHECK_EQ(rl_dispatch_set(0x100000, entry), -1);
    CHECK_EQ(rl_ee_run_unit(m, 0x100000, &unit), RL_OK);
    CHECK(rl_dispatch_find(0x100000) == entry && rl_dispatch_image());
    rl_ee_destroy(m);
}

#include "crash.h"
#include "runner.h"
#include "wiiu.h"

#if defined(__linux__) && UINTPTR_MAX > UINT32_MAX
#include "stop_report.h"
#include <sys/resource.h>

static void fail_indices(void)
{
    struct rlimit limit;
    if (getrlimit(RLIMIT_AS, &limit))
        _Exit(2);
    if (limit.rlim_cur > (1ull << 32))
        limit.rlim_cur = 1ull << 32;
    if (setrlimit(RLIMIT_AS, &limit))
        _Exit(3);
    rl_ctx c = {0};
    c.r[4] = UINT32_MAX;
    c.r[6] = 1;
    rl_wiiu_gx2_find("GX2DrawIndexedImmediateEx")(&c, NULL);
}

TEST(wiiu_stop_report)
{
    check_stop_report(fail_indices, "wiiu", "cannot allocate GX2 draw indices");
}
#endif

#define WORD(x) (uint8_t)((x) >> 24), (uint8_t)((x) >> 16), (uint8_t)((x) >> 8), (uint8_t)(x)
#define ENTRY 0x02000000u

#if defined(__linux__)
static bool fail_threads;
int __real_rl_wiiu_threads_init(rl_ctx *, uint8_t *, uint32_t, uint32_t, uint32_t, uint32_t);
int __wrap_rl_wiiu_threads_init(rl_ctx *, uint8_t *, uint32_t, uint32_t, uint32_t, uint32_t);
int __wrap_rl_wiiu_threads_init(rl_ctx *c, uint8_t *mem, uint32_t at, uint32_t top, uint32_t size, uint32_t info)
{
    if (fail_threads) {
        fail_threads = false;
        return -1;
    }
    return __real_rl_wiiu_threads_init(c, mem, at, top, size, info);
}
#endif

static uint64_t startup_entry(rl_ctx *c, uint8_t *mem)
{
    (void)c;
    (void)mem;
    return RL_OK;
}

TEST(wiiu_start_rejects_a_later_bad_map_without_publishing)
{
    static const uint8_t image[] = {
        'R', 'L', 'W', 'U', WORD(1), WORD(ENTRY), WORD(0), WORD(0), WORD(0), WORD(1),
        WORD(ENTRY), WORD(4), WORD(1), WORD(0), WORD(0), WORD(0),
    };
    const rl_fn_entry entry = {ENTRY, 4, 0, startup_entry};
    const rl_fn_info info = {ENTRY, ENTRY, 4, 0, startup_entry, "main", "main"};
    const rl_fn_map first = {RL_FN_MAP_VERSION, 1, &info, "main", "main", ENTRY, NULL, NULL};
    rl_fn_map later = {0, 0, NULL, "later", "later", ENTRY, NULL, NULL};
    const rl_fn_map *maps[] = {&first, &later};
    const rl_unit u = {.abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .image_id = {7},
                       .fn_count = 1, .fns = &entry, .map_count = 2, .maps = maps};
    CHECK_EQ(rl_wiiu_main(&u, image, sizeof image), 6);
    CHECK_EQ(rl_dispatch_set(RL_WIIU_SLOT_BASE, startup_entry), -1);
    CHECK(rl_dispatch_image() == NULL);
    CHECK(rl_dispatch_find(ENTRY) == NULL);
    rl_fn_hit hit;
    CHECK(!rl_fn_find_guest(ENTRY, &hit));
    later.version = RL_FN_MAP_VERSION;
#if defined(__linux__)
    fail_threads = true;
    CHECK_EQ(rl_wiiu_main(&u, image, sizeof image), 9);
    CHECK(!fail_threads);
    CHECK(!rl_dispatch_image() && !rl_dispatch_find(ENTRY));
    CHECK_EQ(rl_dispatch_set(RL_WIIU_SLOT_BASE, startup_entry), -1);
    CHECK(!rl_fn_find_guest(ENTRY, &hit));
#endif
    CHECK_EQ(rl_wiiu_main(&u, image, sizeof image), 0);
    CHECK_EQ(rl_dispatch_set(RL_WIIU_SLOT_BASE, startup_entry), 0);
    CHECK(rl_dispatch_image() != NULL && rl_dispatch_image()[0] == u.image_id[0]);
    CHECK(rl_dispatch_find(ENTRY) == startup_entry);
    CHECK(rl_fn_find_guest(ENTRY, &hit) && hit.map == &first);
}

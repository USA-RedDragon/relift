#include "../win.h"

static uint64_t lifted(rl_ctx *c, uint8_t *mem) { (void)c; (void)mem; return 0; }
__declspec(dllexport) __attribute__((aligned(4096))) uint8_t landing[8192];
static rl_fn_entry entry = { .guest_size = 1, .fn = lifted };
static rl_win_stub stub = { .guest = 1, .stub = (void *)lifted };
static rl_fn_info fn = { .fn = lifted, .host_sym = "host", .guest_name = "guest" };
static rl_fn_map map = { .version = RL_FN_MAP_VERSION, .count = 1, .fns = &fn, .module = "dll", .shard = "shard" };
static const rl_fn_map *const maps[] = { &map };
static rl_unit unit = { .abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .maps = maps, .map_count = 1, .fns = &entry, .fn_count = 1 };
static const rl_unit *const units[] = { &unit };
__declspec(dllexport) rl_win_desc test_image = {
    .image_id = unit.image_id, .stubs = &stub, .stub_count = 1,
    .magic = RL_WIN_DESC_MAGIC, .size = 4096, .units = units, .unit_count = 1,
};
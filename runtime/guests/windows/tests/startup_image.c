#include "../win.h"

static uint64_t entry(rl_ctx *c, uint8_t *mem)
{
    (void)c;
    (void)mem;
    return RL_OK;
}

static rl_fn_entry fn = {0, 1, 0, entry};
static rl_fn_info info = {0, 0, 1, 0, entry, "fixture", "entry"};
static const rl_fn_map map = {RL_FN_MAP_VERSION, 1, &info, "fixture", "fixture", 0, NULL, NULL};
static const rl_fn_map *maps[] = {&map};
static rl_unit unit = {.abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .fn_count = 1,
                       .fns = &fn, .map_count = 1, .maps = maps, .image_id = {7}};
static const rl_unit *units[] = {&unit};
__declspec(dllexport) rl_win_desc description = {.magic = RL_WIN_DESC_MAGIC, .name = "fixture", .size = 0x1000,
                                               .image_id = unit.image_id, .units = units, .unit_count = 1};

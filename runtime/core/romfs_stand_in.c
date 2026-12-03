/**
 * @file romfs_stand_in.c
 * @brief The stand-ins mods declare for damaged RomFS files: see relift/romfs.h.
 */
#include <relift/romfs.h>

static rl_romfs_stand_in g_ins[RL_ROMFS_STAND_INS_MAX];
static size_t g_n;

int rl_romfs_stand_in_add(const char *path, const char *with, rl_romfs_when when, int32_t mod)
{
    if (!path || !with || g_n >= RL_ROMFS_STAND_INS_MAX)
        return -1;
    g_ins[g_n++] = (rl_romfs_stand_in) { path, with, when, mod };
    return 0;
}

size_t rl_romfs_stand_in_count(void) { return g_n; }

const rl_romfs_stand_in *rl_romfs_stand_in_get(size_t i) { return i < g_n ? &g_ins[i] : NULL; }

void rl_romfs_stand_ins_reset(void) { g_n = 0; }

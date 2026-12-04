/**
 * @file romfs_stand_in.c
 * @brief The stand-ins mods declare for damaged RomFS files: see relift/romfs.h.
 */
#include <relift/romfs.h>

#include <stdatomic.h>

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

static const rl_romfs_reader *_Atomic g_reader;

void rl_romfs_set_reader(const rl_romfs_reader *r) { atomic_store(&g_reader, r); }

uint8_t *rl_romfs_read(const char *path, size_t *n)
{
    const rl_romfs_reader *r = atomic_load(&g_reader);
    return r && r->read ? r->read(path, n) : NULL;
}

void rl_romfs_list(const char *dir, void (*each)(void *user, const char *path), void *user)
{
    const rl_romfs_reader *r = atomic_load(&g_reader);
    if (r && r->list)
        r->list(dir, each, user);
}

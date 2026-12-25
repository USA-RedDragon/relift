/**
 * @file sysutil.c
 * @brief The system event callbacks of cellSysutil (PSL1GHT's
 * sysutil/sysutil.h, MIT): four slots, each a callback and its user data.
 * relift raises no system event yet (no XMB, no exit request), so
 * cellSysutilCheckCallback has nothing to deliver and returns at once.
 * A slot past 3 or a NULL callback gives CELL_SYSUTIL_ERROR_VALUE,
 * 0x8002b101 (inferred).
 */
#include "pad.h"
#include "ps3.h"

#include <string.h>

#define SLOTS 4u
#define SYSUTIL_EVALUE 0x8002b101u

static struct {
    uint32_t fn[SLOTS];
    uint32_t data[SLOTS];
} g;

static uint64_t register_callback(rl_ctx *c)
{
    uint32_t slot = (uint32_t)c->r[3], fn = (uint32_t)c->r[4];
    if (slot >= SLOTS || !fn)
        return SYSUTIL_EVALUE;
    g.fn[slot] = fn;
    g.data[slot] = (uint32_t)c->r[5];
    return RL_PS3_OK;
}

static uint64_t unregister_callback(rl_ctx *c)
{
    uint32_t slot = (uint32_t)c->r[3];
    if (slot >= SLOTS)
        return SYSUTIL_EVALUE;
    g.fn[slot] = 0;
    g.data[slot] = 0;
    return RL_PS3_OK;
}

static uint64_t check_callback(rl_ctx *c)
{
    (void)c;
    return RL_PS3_OK;
}

static const struct {
    uint32_t nid;
    const char *name;
    uint64_t (*fn)(rl_ctx *c);
} g_table[] = {
    {0x9d98afa0u, "cellSysutilRegisterCallback", register_callback},
    {0x02ff3c1bu, "cellSysutilUnregisterCallback", unregister_callback},
    {0x189a74dau, "cellSysutilCheckCallback", check_callback},
};

uint64_t (*rl_ps3_sysutil_import(const char *library, uint32_t nid, const char **name))(rl_ctx *c)
{
    if (strcmp(library, "cellSysutil"))
        return NULL;
    for (size_t i = 0; i < sizeof g_table / sizeof g_table[0]; i++)
        if (g_table[i].nid == nid) {
            if (name)
                *name = g_table[i].name;
            return g_table[i].fn;
        }
    return NULL;
}

void rl_ps3_sysutil_reset(void) { memset(&g, 0, sizeof g); }

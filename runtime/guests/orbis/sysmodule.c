/** @file sysmodule.c
 * @brief Process-local PS5 system-module registration. No host module is loaded.
 * Native initial status and first load/unload: obSCEne de5efc406319ade18df00654025494804405a7fb,
 * reports/hardware/report-20261013-172400.log:1950-2008,6522-6540. The first-load result
 * for other named IDs is an inference; their initial status is not inferred.
 * The 13.60 status census (orezraey gist cd0ba9c059768de8cba81383c6847aa5,
 * revision 36d915a8409c7e1a49ad668551da71c166e57494, psysmod3.log:4) measured
 * the four unknown IDs tagged UNLOADED_ASSUME_FIRST_LOAD as initially unloaded.
 * Accepting their first load is Relift compatibility policy, not a native load measurement.
 * That revision's psysmod2.log:15-23 measured reference counting on 0x008c only.
 * Relift infers this behavior for other accepted IDs, without releasing native preloads.
 * See docs/reference/orbis-sysmodule-census.md for the 13.60 standalone payload status
 * and the 12.40 obSCEne test-app load sweep. Neither excludes a preload in a game.
 * For PlayGo (0x0083), Relift assumes the initial status and first-load result and
 * infers counting from the 0x008c sequence. The SysmoduleFirstLoad control permits an
 * inferred counted registration for status-only rows, not an actual module load.
 */
#include "orbis_int.h"
#include "orbis_companion.h"
#include "hle_handlers.h"

#include <inttypes.h>
#include <limits.h>
#include <stdatomic.h>

#define SYSMODULE_INVALID UINT32_C(0x805a1000)
#define SYSMODULE_NOT_LOADED UINT32_C(0x805a1001)
#define COUNT_MASK (UINT_MAX >> 2)
#define EVER_LOADED (COUNT_MASK + 1)
#define STATUS_WARNED (EVER_LOADED << 1)

static struct sysmodule {
    uint32_t id;
    const char *name;
    enum { UNMEASURED, UNLOADED, PRELOADED, UNLOADED_ASSUME_FIRST_LOAD, UNLOADED_ASSUME_STATUS_ONLY } initial;
    atomic_uint state;
} modules[] = {
#include "sysmodule_ids.inc"
};

void rl_orbis_sysmodule_reset(void)
{
    for (size_t i = 0; i < sizeof modules / sizeof modules[0]; i++)
        atomic_store(&modules[i].state, 0);
}

static bool invalid_module(uint32_t id)
{
    switch (id) {
    case 0x0008:
    case 0x000e:
    case 0x0015:
    case 0x0024:
    case 0x0080:
        return true;
    default:
        return false;
    }
}

static struct sysmodule *find_module(uint32_t id)
{
    size_t lo = 0, hi = sizeof modules / sizeof modules[0];
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (modules[mid].id == id)
            return &modules[mid];
        if (modules[mid].id < id)
            lo = mid + 1;
        else
            hi = mid;
    }
    return NULL;
}

uint64_t h_sceSysmoduleIsLoaded(rl_orbis_call *k)
{
    const uint32_t id = (uint32_t)k->a[0];
    if (rl_orbis_ps5_space() && (id == 0 || id == 0x7fff || invalid_module(id)))
        return SYSMODULE_INVALID;
    struct sysmodule *m = find_module(id);
    const char *name = m ? m->name : NULL;
    enum rl_orbis_companion_load bundled = rl_orbis_sysmodule_companion(id, &name, NULL);
    if (bundled == RL_COMPANION_READY)
        return 0;
    if (bundled != RL_COMPANION_ABSENT)
        rl_orbis_stop_import_args_detail(k->a, "orbis-sysmodule", "sceSysmoduleIsLoaded",
                                         "bundled module status is not verified", name);
    if (!rl_orbis_ps5_space()) {
        if (id == 0x0080 || id == 0x008c || id == 0x008d)
            return SYSMODULE_NOT_LOADED;
        rl_orbis_stop_import_args(k->a, "orbis-sysmodule", "sceSysmoduleIsLoaded", "unmeasured PS4 module status");
    }
    if (m) {
        const unsigned state = atomic_load(&m->state);
        if ((state & COUNT_MASK) || m->initial == PRELOADED)
            return 0;
        if ((state & EVER_LOADED) || m->initial == UNLOADED)
            return SYSMODULE_NOT_LOADED;
        if (m->initial == UNLOADED_ASSUME_FIRST_LOAD || m->initial == UNLOADED_ASSUME_STATUS_ONLY) {
            if (!(atomic_fetch_or(&m->state, STATUS_WARNED) & STATUS_WARNED))
                rl_log(RL_LOG_WARN, "orbis-sysmodule", "assuming initially unloaded for %s (0x%04" PRIx32 ")", m->name, id);
            return SYSMODULE_NOT_LOADED;
        }
    }
    rl_orbis_stop_import_args_detail(k->a, "orbis-sysmodule", "sceSysmoduleIsLoaded",
                                     "module status is not verified", m ? m->name : NULL);
}

/** @brief A prelinked companion is not a registration. The relink ABI carries no companion
 * names or start addresses; libSceNpCppWebApi may be bundled, and must not report a start that did not run.
 */
static uint64_t transition(rl_orbis_call *k, const char *api, bool load)
{
    const uint32_t id = (uint32_t)k->a[0];
    if (invalid_module(id))
        return SYSMODULE_INVALID;
    struct sysmodule *m = find_module(id);
    const char *name = m ? m->name : NULL;
    enum rl_orbis_companion_load bundled = rl_orbis_sysmodule_companion(id, &name, load ? k->c : NULL);
    if (load && (bundled == RL_COMPANION_READY || bundled == RL_COMPANION_LEAVING))
        return 0;
    if (bundled != RL_COMPANION_ABSENT)
        rl_orbis_stop_import_args_detail(k->a, "orbis-sysmodule", api,
                                         load ? "bundled module start is not verified" : "bundled module unload is not verified", name);
    const bool status_only = m && m->initial == UNLOADED_ASSUME_STATUS_ONLY;
    if (m && id != 0x0115 && (!status_only || rl_orbis_local_control("SysmoduleFirstLoad"))) {
        unsigned state = atomic_load(&m->state);
        for (;;) {
            if (status_only && !load && !(state & EVER_LOADED))
                break;
            const unsigned refs = state & COUNT_MASK;
            if (load && refs == COUNT_MASK)
                rl_orbis_stop_import_args_detail(k->a, "orbis-sysmodule", api, "system module load count is exhausted", m->name);
            if (!load && refs == 0) {
                if (m->initial == PRELOADED)
                    break;
                return SYSMODULE_NOT_LOADED;
            }
            const unsigned next = (state & STATUS_WARNED) | EVER_LOADED | (load ? refs + 1 : refs - 1);
            if (atomic_compare_exchange_weak(&m->state, &state, next)) {
                if (load && !(state & EVER_LOADED) && (status_only || m->initial == UNLOADED_ASSUME_FIRST_LOAD))
                    rl_log(RL_LOG_WARN, "orbis-sysmodule", "accepting unmeasured first load for %s (0x%04" PRIx32 ")", m->name, id);
                return 0;
            }
        }
    }
    rl_orbis_stop_import_args_detail(k->a, "orbis-sysmodule", api, "module transition is not verified", name);
}

uint64_t h_sceSysmoduleLoadModule(rl_orbis_call *k)
{
    return transition(k, "sceSysmoduleLoadModule", true);
}

uint64_t h_sceSysmoduleUnloadModule(rl_orbis_call *k)
{
    return transition(k, "sceSysmoduleUnloadModule", false);
}

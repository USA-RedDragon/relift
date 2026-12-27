#ifndef RELIFT_ORBIS_COMPANION_H
#define RELIFT_ORBIS_COMPANION_H

#include "orbis.h"

/** @brief Runner metadata; dependency indices refer to this table, not the image table. */
typedef struct rl_orbis_companion {
    const char *name;
    const char *unavailable;
    uint64_t image_base;
    uint64_t entry, init, fini;
    rl_orbis_image_range preinit, init_array, fini_array;
    const size_t *dependencies;
    size_t dependency_count;
    size_t tls_module_id;
    uint32_t sysmodule_id;
    bool startup, needs_tls;
} rl_orbis_companion;

/** @brief Starts with a complete companion inventory without changing the lifted-program ABI. */
int rl_orbis_run_with_companions(const rl_orbis_program *p, const rl_orbis_companion *companions, size_t count);
enum rl_orbis_companion_load { RL_COMPANION_ABSENT, RL_COMPANION_UNVERIFIED, RL_COMPANION_READY, RL_COMPANION_LEAVING };

/** @brief Query a bundled module; a non-null context permits its supported first start. */
enum rl_orbis_companion_load rl_orbis_sysmodule_companion(uint32_t id, const char **name, rl_ctx *c);

#endif

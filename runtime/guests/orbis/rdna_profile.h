/** @file rdna_profile.h
 * @brief Opt-in RDNA 2 ISA rules, unproven on PS5. No launch values or draw authority. */
#ifndef RL_ORBIS_RDNA_PROFILE_H
#define RL_ORBIS_RDNA_PROFILE_H

#include <stdbool.h>

typedef struct rl_orbis_rdna_profile rl_orbis_rdna_profile;

enum rl_orbis_rdna_isa {
    RL_RDNA_ENTRY_STATE = 1u << 0,
    RL_RDNA_DUMMY_EXEC = 1u << 1,
    RL_RDNA_MERGED_LAYOUT = 1u << 2,
    RL_RDNA_USER_ORDER = 1u << 3,
    RL_RDNA_WORKGROUP_LIMIT = 1u << 4,
    RL_RDNA_BARRIER = 1u << 5,
    RL_RDNA_ALLOC_REQUEST = 1u << 6,
    RL_RDNA_ALLOC_FIELDS = 1u << 7,
    RL_RDNA_MESSAGE_SENT = 1u << 8,
    RL_RDNA_EXPORT_WAIT = 1u << 9,
    RL_RDNA_EXPORT_ORDER = 1u << 10,
};

/** @brief Evidence identifiers only. Not accepted by the ISA profile. */
enum rl_orbis_rdna_public_source {
    RL_RDNA_SOURCE_REG_FIELDS = 1u << 12,
    RL_RDNA_SOURCE_FAST_SIZE = 1u << 13,
    RL_RDNA_SOURCE_MESH_CONFIG = 1u << 14,
    RL_RDNA_SOURCE_MESH_WAVES = 1u << 15,
    RL_RDNA_SOURCE_THREAD_INDEX = 1u << 16,
    RL_RDNA_SOURCE_GROUP_COUNTS = 1u << 17,
    RL_RDNA_SOURCE_USERS8 = 1u << 18,
    RL_RDNA_SOURCE_NGG_VGPRS = 1u << 19,
    RL_RDNA_SOURCE_PASSTHROUGH = 1u << 20,
    RL_RDNA_SOURCE_OFFSET_PAIR = 1u << 21,
    RL_RDNA_SOURCE_FLAT_ID = 1u << 22,
    RL_RDNA_SOURCE_INDEXED_GROUP = 1u << 23,
    RL_RDNA_SOURCE_MESH_ORDER = 1u << 24,
    RL_RDNA_SOURCE_HIDDEN_THREADS = 1u << 25,
    RL_RDNA_SOURCE_WAVE_ZERO_SEND = 1u << 26,
    RL_RDNA_SOURCE_VERT_IN_LANE = 1u << 27,
    RL_RDNA_SOURCE_MESH_SEND = 1u << 28,
};

/** @brief NULL unless the exact local AgcRdna2Geometry control is set. */
const rl_orbis_rdna_profile *rl_orbis_rdna_profile_get(void);

/** @brief Validate identity and current permission without dereferencing caller storage. */
bool rl_orbis_rdna_profile_valid(const rl_orbis_rdna_profile *profile);

/** @brief Require a nonempty mask of documented rules, logging each once per process. */
bool rl_orbis_rdna_profile_require(const rl_orbis_rdna_profile *profile, unsigned facts);

#endif

/** @file rdna_profile.h
 * @brief AMD RDNA 2 ISA assumptions, not confirmed on PS5. No launch values or draw authority. */
#ifndef RL_ORBIS_RDNA_PROFILE_H
#define RL_ORBIS_RDNA_PROFILE_H

enum rl_orbis_rdna_isa {
    /** @brief PS5 assumption (AMD 70648 p. 23), not confirmed on PS5.
     * Program address from SPI program low/high; TRAPSTS starts zero; rounding/denorm/debug/clamp and
     * exception enables follow RSRC controls. Not a reset value for SCC/VCC, not a no-debugger proof. */
    RL_RDNA_ENTRY_STATE = 1u << 0,
    /** @brief PS5 assumption (AMD 70648 p. 23), not confirmed on PS5.
     * Merged ES+GS starts with a nonzero placeholder EXEC; shader computes the real mask. Neither half
     * individually known; not an all-active guarantee. */
    RL_RDNA_DUMMY_EXEC = 1u << 1,
    /** @brief PS5 assumption (AMD 70648 p. 24), not confirmed on PS5.
     * ES+GS scalar row 3: TGsize 31:28, WaveInSubgroup 27:24, GSWaveID 23:16, GSPrimCount 15:8,
     * ESVertCount 7:0. No value, zero encoding or enumeration inferred. */
    RL_RDNA_MERGED_LAYOUT = 1u << 2,
    /** @brief PS5 assumption (AMD 70648 pp. 23–24), not confirmed on PS5.
     * Enabled SGPR inputs pack consecutively. GS rows 0–1 user-data address, 2 ring/control, 3 merged
     * word, 4 off-chip LDS and 5 scratch conditional, 6–7 program address, then GS user words per
     * user_sgpr. No unconditional s8 base or substitution of a guessed shorter prefix. */
    RL_RDNA_USER_ORDER = 1u << 3,
    /** @brief PS5 assumption (AMD 70648 p. 29), not confirmed on PS5.
     * General limit 1024 work-items (16 Wave64 or 32 Wave32), not a FAST group size. */
    RL_RDNA_WORKGROUP_LIMIT = 1u << 4,
    /** @brief PS5 assumption (AMD 70648 p. 29), not confirmed on PS5.
     * Barrier joins remaining live waves of the workgroup; early ENDPGM can remove a participant. Not
     * allocation acknowledgement. */
    RL_RDNA_BARRIER = 1u << 5,
    /** @brief PS5 assumption (AMD 70648 p. 100), not confirmed on PS5.
     * Primitive shader must request output space before export. */
    RL_RDNA_ALLOC_REQUEST = 1u << 6,
    /** @brief PS5 assumption (AMD 70648 p. 129), not confirmed on PS5.
     * GS allocation message 9: M0 bits 9:0 vertices and 22:12 primitives. No extension into bit 10. */
    RL_RDNA_ALLOC_FIELDS = 1u << 7,
    /** @brief PS5 assumption (AMD 70648 p. 30), not confirmed on PS5.
     * S_SENDMSG contributes to LGKM until sent, not until a peer acknowledges. */
    RL_RDNA_MESSAGE_SENT = 1u << 8,
    /** @brief PS5 assumption (AMD 70648 p. 100), not confirmed on PS5.
     * EXEC and VGPRs sampled at bus grant; protect until export data sent with EXPCNT. SKIP_EXPORT
     * suppresses exports. */
    RL_RDNA_EXPORT_WAIT = 1u << 9,
    /** @brief PS5 assumption (AMD 70648 pp. 30, 100), not confirmed on PS5.
     * Same-type exports complete in order; different types may reorder. No cross-wave or logical slot
     * order follows. */
    RL_RDNA_EXPORT_ORDER = 1u << 10,
};

/** @brief Driver and compiler evidence only, never ISA authority. */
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

#endif

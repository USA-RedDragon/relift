/**
 * @file slot1.h
 * @brief Optional per-machine Slot-1 AUXSPI device for statically linked code.
 * Callbacks run synchronously on the emulation thread; ticks are absolute NDS
 * scheduler ticks (67,027,964 per second). Do not reenter the machine except
 * to schedule or cancel IREQ or mark the persistent image dirty. ROMCTRL is separate.
 */
#ifndef RELIFT_NDS_SLOT1_H
#define RELIFT_NDS_SLOT1_H

#include <relift/abi_core.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct rl_nds rl_nds;

typedef struct rl_nds_slot1_device {
    void *opaque;
    /** @brief Assert before the first byte; release after a non-held byte or on leaving enabled serial mode. */
    void (*select)(void *opaque, bool asserted, uint64_t tick);
    /** @brief One full-duplex byte at its accepted write tick. Edges bracketing the byte carry the same tick. */
    uint8_t (*transfer)(void *opaque, uint8_t tx, uint64_t tick);
    /** @brief Optional protocol reset on install and cartridge reset; retain persistent data. */
    void (*reset)(void *opaque, uint64_t tick);
    /** @brief Optional final disposal, including any open transaction. The scheduler may already be gone. */
    void (*destroy)(void *opaque);
    /** @brief Optional caller-owned persistent image. Set both fields or neither. */
    uint8_t *save_data;
    size_t save_size;
} rl_nds_slot1_device;

/** @brief Record the last guest write to the installed persistent image. */
RL_RUNTIME_API void rl_nds_slot1_dirty(rl_nds *m, uint64_t tick);

/**
 * @brief Install once before running the CPUs. Copies the descriptor; opaque
 * must live until destroy. Returns 0 or -1 for a duplicate or missing machine,
 * descriptor, select or transfer. Without a device AUXSPI uses the stock chip.
 */
RL_RUNTIME_API int rl_nds_slot1_install(rl_nds *m, const rl_nds_slot1_device *device);

/**
 * @brief Schedule one CARD_IREQ edge for the slot owner at delivery, replacing
 * any pending edge. UINT64_MAX cancels. Returns 0 or -1 without an installed
 * device and attached scheduler. Never call during destruction.
 */
RL_RUNTIME_API int rl_nds_slot1_ireq(rl_nds *m, uint64_t tick);

#ifdef __cplusplus
}
#endif
#endif

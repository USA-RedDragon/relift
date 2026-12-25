/**
 * @file relift/cp1610/hook.h
 * @brief The bus a CP1610 machine implements: 16-bit word reads and writes
 * at word addresses, each call with the clock of the access, and the
 * scheduler device that maps a range of word addresses the guest's I/O map
 * names devices (relift/cp1610/abi.h) onto it.
 *
 * An access of size 2 is one word. An access of size 1 is narrow, the way
 * an 8-bit device sits on the low half of the bus: a read gives the low byte
 * of the word the machine returns, a write sends the byte zero-extended.
 */
#ifndef RELIFT_CP1610_HOOK_H
#define RELIFT_CP1610_HOOK_H

#include <relift/cp1610/abi.h>
#include <relift/sched.h>

/** @brief The machine's side of the bus. A NULL read gives 0xFFFF and a NULL write drops the word. */
typedef struct rl_cp1610_bus {
    /** @brief Passed to every callback. */
    void *opaque;
    /** @brief The word at word address addr. */
    uint16_t (*read)(void *opaque, uint16_t addr, uint64_t now);
    /** @brief Writes value at word address addr. */
    void (*write)(void *opaque, uint16_t addr, uint16_t value, uint64_t now);
} rl_cp1610_bus;

/** @brief The device that serves a range of word addresses through a bus. */
typedef struct rl_cp1610_bus_device {
    /** @brief The scheduler device; its opaque is this record. */
    rl_device dev;
    /** @brief The machine's bus. */
    const rl_cp1610_bus *bus;
} rl_cp1610_bus_device;

/** @brief A read of size bytes (2, or 1 for the narrow low byte) at word address addr through bus at tick now. */
RL_RUNTIME_API uint64_t rl_cp1610_bus_read(const rl_cp1610_bus *bus, uint64_t addr, uint32_t size, uint64_t now);
/** @brief A write of size bytes (2, or 1 for the narrow low byte) at word address addr through bus at tick now. */
RL_RUNTIME_API void rl_cp1610_bus_write(const rl_cp1610_bus *bus, uint64_t addr, uint32_t size, uint64_t value,
                                        uint64_t now);
/** @brief Fills d for bus, adds it to s and maps word addresses [addr, addr + words) to it. Returns 0, or -1. */
RL_RUNTIME_API int rl_cp1610_bus_map(rl_sched *s, rl_cp1610_bus_device *d, const rl_cp1610_bus *bus, uint64_t addr,
                                     uint64_t words);

#endif

/**
 * @file relift/s1c88/hook.h
 * @brief What an S1C88 machine implements: the interrupt sources (the NMI
 * and IRQ1 to IRQ3 of the peripheral circuit, each with its vector), the
 * oscillator that SLP stops, and a bus of byte callbacks with the clock of
 * each access, with the scheduler device that maps a range of the 24-bit
 * address space onto it.
 */
#ifndef RELIFT_S1C88_HOOK_H
#define RELIFT_S1C88_HOOK_H

#include <relift/s1c88/abi.h>
#include <relift/sched.h>

/** @brief The machine's interrupt sources, as the S1C88 layer sees them. */
typedef struct rl_s1c88_ints {
    /** @brief Passed to every callback. */
    void *opaque;
    /**
     * @brief The request of highest priority: its level (RL_S1C88_LEVEL_NMI,
     * or 3 to 1 for IRQ3 to IRQ1) with its entry number (the vector address
     * over 2) in *entry, or 0 when nothing is requested. NULL: never.
     */
    uint8_t (*pending)(void *opaque, uint8_t *entry);
    /** @brief The CPU takes the request of entry (IACK): the source clears it when it is an edge. Optional. */
    void (*ack)(void *opaque, uint8_t entry);
    /** @brief SLP stopped the oscillator (running 0) or the interrupt that ends it started it again (1). Optional. */
    void (*oscillator)(void *opaque, int running);
} rl_s1c88_ints;

/** @brief The machine's side of a bus range. A NULL read gives 0xFF; a NULL write drops the byte. */
typedef struct rl_s1c88_bus {
    /** @brief Passed to every callback. */
    void *opaque;
    /** @brief The byte at the 24-bit addr at tick now. */
    uint8_t (*read)(void *opaque, uint32_t addr, uint64_t now);
    /** @brief A byte written to the 24-bit addr at tick now. */
    void (*write)(void *opaque, uint32_t addr, uint8_t value, uint64_t now);
} rl_s1c88_bus;

/** @brief The device that serves a range of the address space through a bus. */
typedef struct rl_s1c88_bus_device {
    /** @brief The scheduler device; its opaque is this record. */
    rl_device dev;
    /** @brief The machine's bus. */
    const rl_s1c88_bus *bus;
} rl_s1c88_bus_device;

/** @brief A read of the byte at addr through bus at tick now. */
RL_RUNTIME_API uint8_t rl_s1c88_bus_read(const rl_s1c88_bus *bus, uint64_t addr, uint64_t now);
/** @brief A write of the byte at addr through bus at tick now. */
RL_RUNTIME_API void rl_s1c88_bus_write(const rl_s1c88_bus *bus, uint64_t addr, uint8_t value, uint64_t now);
/**
 * @brief Fills d for bus, adds it to s and maps [first, first + size) to it.
 * An access of more than one byte is split into bytes at rising addresses.
 * Returns 0, or -1.
 */
RL_RUNTIME_API int rl_s1c88_bus_map(rl_sched *s, rl_s1c88_bus_device *d, const rl_s1c88_bus *bus, uint32_t first,
                                    uint32_t size);

#endif

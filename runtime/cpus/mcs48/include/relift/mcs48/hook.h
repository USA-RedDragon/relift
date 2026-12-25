/**
 * @file relift/mcs48/hook.h
 * @brief The bus an MCS-48 machine implements: external data memory (MOVX),
 * the ports, PROG and the 8243 expander, the test and interrupt pins, each
 * call with the machine cycle of the access, and the scheduler device that
 * maps the lifted code's device addresses (relift/mcs48/abi.h) onto it.
 */
#ifndef RELIFT_MCS48_HOOK_H
#define RELIFT_MCS48_HOOK_H

#include <relift/mcs48/abi.h>
#include <relift/sched.h>

/**
 * @brief The machine's side of the bus. Every callback gets the opaque
 * pointer and the scheduler tick of the access; a NULL callback reads 0xFF
 * (0 for the pins) and drops writes.
 */
typedef struct rl_mcs48_bus {
    /** @brief Passed to every callback. */
    void *opaque;
    /** @brief MOVX A,@Rr: the byte at external data address addr. */
    uint8_t (*movx_read)(void *opaque, uint8_t addr, uint64_t now);
    /** @brief MOVX @Rr,A. */
    void (*movx_write)(void *opaque, uint8_t addr, uint8_t value, uint64_t now);
    /** @brief IN or INS: the pins of port (0 BUS, 1 P1, 2 P2). */
    uint8_t (*port_in)(void *opaque, unsigned port, uint64_t now);
    /** @brief OUTL, ANL, ORL to port (0 BUS, 1 P1, 2 P2): the latch value driven. */
    void (*port_out)(void *opaque, unsigned port, uint8_t value, uint64_t now);
    /** @brief PROG, driven low (0) and high (1) around an 8243 transfer on P2's low nibble. */
    void (*prog)(void *opaque, uint8_t level, uint64_t now);
    /** @brief The level of test pin T0 (pin 0) or T1 (pin 1), nonzero when high. */
    uint8_t (*test)(void *opaque, unsigned pin, uint64_t now);
    /** @brief The INT pin, nonzero while asserted. */
    uint8_t (*int_pin)(void *opaque, uint64_t now);
    /** @brief ENT0 CLK: the T0 clock output is enabled. */
    void (*t0_clock)(void *opaque, uint64_t now);
} rl_mcs48_bus;

/** @brief The device that serves RL_MCS48_XRAM to RL_MCS48_IO_END through a bus. */
typedef struct rl_mcs48_bus_device {
    /** @brief The scheduler device; its opaque is this record. */
    rl_device dev;
    /** @brief The machine's bus. */
    const rl_mcs48_bus *bus;
} rl_mcs48_bus_device;

/** @brief A read of the device addresses through bus at tick now (the device's read handler). */
RL_RUNTIME_API uint64_t rl_mcs48_bus_read(const rl_mcs48_bus *bus, uint64_t addr, uint64_t now);
/** @brief A write of the device addresses through bus at tick now (the device's write handler). */
RL_RUNTIME_API void rl_mcs48_bus_write(const rl_mcs48_bus *bus, uint64_t addr, uint8_t value, uint64_t now);
/**
 * @brief Fills d for bus, adds it to s and maps RL_MCS48_XRAM to
 * RL_MCS48_IO_END to it. d and bus must outlive s. Returns 0, or -1 when
 * the scheduler refuses the device or the range.
 */
RL_RUNTIME_API int rl_mcs48_bus_map(rl_sched *s, rl_mcs48_bus_device *d, const rl_mcs48_bus *bus);

#endif

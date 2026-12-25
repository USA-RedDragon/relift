/**
 * @file relift/f8/hook.h
 * @brief The bus an F8 machine implements: the I/O ports (the CPU's ports 0
 * and 1 and those of a PSU or SMI from 4 on) and the vector of the
 * interrupting device, each call with the clock of the access, and the
 * scheduler device that maps the lifted code's device addresses
 * (relift/f8/abi.h) onto it.
 */
#ifndef RELIFT_F8_HOOK_H
#define RELIFT_F8_HOOK_H

#include <relift/f8/abi.h>
#include <relift/sched.h>

/** @brief The machine's side of the bus. A NULL callback reads 0 (ports) or 0xFF (vector) and drops writes. */
typedef struct rl_f8_bus {
    /** @brief Passed to every callback. */
    void *opaque;
    /** @brief IN or INS: the byte of port. */
    uint8_t (*port_in)(void *opaque, uint8_t port, uint64_t now);
    /** @brief OUT or OUTS: the byte written to port. */
    void (*port_out)(void *opaque, uint8_t port, uint8_t value, uint64_t now);
    /** @brief The 16-bit vector of the interrupting device, read by the interrupt entry. */
    uint16_t (*vector)(void *opaque, uint64_t now);
} rl_f8_bus;

/** @brief The device that serves RL_F8_PORT to RL_F8_WINDOW through a bus. */
typedef struct rl_f8_bus_device {
    /** @brief The scheduler device; its opaque is this record. */
    rl_device dev;
    /** @brief The machine's bus. */
    const rl_f8_bus *bus;
} rl_f8_bus_device;

/** @brief A read of a port or vector byte through bus at tick now. */
RL_RUNTIME_API uint64_t rl_f8_bus_read(const rl_f8_bus *bus, uint64_t addr, uint64_t now);
/** @brief A write of a port through bus at tick now. */
RL_RUNTIME_API void rl_f8_bus_write(const rl_f8_bus *bus, uint64_t addr, uint8_t value, uint64_t now);
/** @brief Fills d for bus, adds it to s and maps RL_F8_PORT to RL_F8_WINDOW to it. Returns 0, or -1. */
RL_RUNTIME_API int rl_f8_bus_map(rl_sched *s, rl_f8_bus_device *d, const rl_f8_bus *bus);

#endif

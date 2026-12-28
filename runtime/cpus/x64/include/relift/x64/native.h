/** @file relift/x64/native.h
 * @brief Entry to closed, preplanned x86-64 code on Linux.
 */
#ifndef RELIFT_X64_NATIVE_H
#define RELIFT_X64_NATIVE_H

#include <stdbool.h>
#include <relift/x64/abi.h>

/** @brief Call a build-time proven lifted leaf with the exact guest return address in c->pc.
 * Return RL_OK only on a normal return to that address and original SP, RL_PENDING for a
 * pending record, or -1 for an invalid transition. Never follow an unexpected return.
 */
RL_RUNTIME_API int rl_x64_native_leaf(rl_ctx *c, uint8_t *mem, uint64_t target,
                                      bool (*write_slot)(uint64_t, const void *, size_t));

/** @brief Map whole immutable pages of the main executable RX at a vacant guest address, or return -1. */
RL_RUNTIME_API int rl_x64_native_view(uint64_t addr, const uint8_t *image, size_t size);

/** @brief Reason a trusted native image returned to its host stack. */
typedef enum { RL_X64_IMAGE_FAULT, RL_X64_IMAGE_FETCH, RL_X64_IMAGE_SYSCALL, RL_X64_IMAGE_INTERRUPT, RL_X64_IMAGE_RETIRED } rl_x64_image_event;
typedef struct {
    rl_x64_image_event event;
    int signal_number, signal_code;
    uint64_t vector, error;
    bool trace_retry;
    bool (*watch)(void (*wake)(void *), void *arg);
    uint64_t address;
} rl_x64_image_stop;

/** @brief Check required host features and compare reciprocal curves with Zen 2. */
RL_RUNTIME_API const char *rl_x64_image_profile(bool zen2, unsigned *different);

/** @brief Run a trusted linked image to one synchronous boundary. Requires SUD and kernel FSGSBASE.
 * Return zero on a boundary, -2 on alternate stack exhaustion and -1 on other bridge failures.
 */
RL_RUNTIME_API int rl_x64_native_image(rl_ctx *c, rl_x64_image_stop *stop);

/** @brief A planned UD2 at host address pc; next skips the whole original instruction. */
typedef struct {
    uint64_t pc;
    uint64_t next;
    /** @brief Zero for SYSCALL, otherwise a build-time service identifier. */
    uint64_t arg;
} rl_x64_native_site;

/**
 * @brief Run from c->pc with sites sorted by address. The final site must not return.
 *
 * The caller supplies immutable RX code and proves the entry and each continuation. The caller
 * must check support for any SIMD operations and exclude x87, unmasked exceptions, segment
 * overrides and untranslatable memory accesses. Serialize native intervals across threads;
 * after relinquishing SIGILL and SIGSYS, a service may reenter on its own guest context.
 * The caller supplies a thread with Syscall User Dispatch off.
 * Dispatch runs on the host stack with the original mem and site arg. It must return nonzero
 * to stop (returned verbatim), or leave c->pc at next to resume. Bridge failures return -1.
 */
RL_RUNTIME_API int rl_x64_native_run(rl_ctx *c, uint8_t *mem, const rl_x64_native_site *sites, size_t count,
                                     int (*dispatch)(rl_ctx *, uint8_t *, uint64_t));

#endif

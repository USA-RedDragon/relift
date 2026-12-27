/** @file relift/x64/native.h
 * @brief Entry to closed, preplanned x86-64 code on Linux.
 */
#ifndef RELIFT_X64_NATIVE_H
#define RELIFT_X64_NATIVE_H

#include <relift/x64/abi.h>

/** @brief Map whole immutable pages of the main executable RX at a vacant guest address, or return -1. */
RL_RUNTIME_API int rl_x64_native_view(uint64_t addr, const uint8_t *image, size_t size);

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

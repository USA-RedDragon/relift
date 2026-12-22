/**
 * @file relift/sm83/hook.h
 * @brief What the runtime gives a bundled mod's hooks on the SM83: the guest layer's peek, poke and call, and the
 * hook call of a guest function (relift/sm83/mod.h is the C a hook writes).
 */
#ifndef RELIFT_SM83_HOOK_H
#define RELIFT_SM83_HOOK_H

#include <relift/sm83/abi.h>

/**
 * @brief What a guest layer gives the hooks of its machine: a peek and a poke of the bus (no cycles charged), and the
 * run of a guest function from inside an open instruction. A NULL entry is the plain memory model: mem is the 64 KiB
 * window and the call enters the dispatch table.
 */
typedef struct rl_sm83_hook_ops {
    /** @brief The byte at a, as the debugger sees the bus. */
    uint8_t (*peek)(rl_ctx *c, uint16_t a);
    /** @brief Writes v at a as a CPU store, without charging cycles. */
    void (*poke)(rl_ctx *c, uint16_t a, uint8_t v);
    /** @brief Runs the guest function at fn with the stack and registers set, to its return: RL_OK, else a pending stop. */
    int (*call)(rl_ctx *c, uint8_t *mem, uint16_t fn);
} rl_sm83_hook_ops;

/** @brief Sets the hook ops of the guest layer (NULL: the plain memory model). */
RL_RUNTIME_API void rl_sm83_set_hook_ops(const rl_sm83_hook_ops *ops);
/** @brief A hook's peek of the byte at a. */
RL_RUNTIME_API uint8_t rl_sm83_hook_peek(rl_ctx *c, uint8_t *mem, uint16_t a);
/** @brief A hook's poke of v at a. */
RL_RUNTIME_API void rl_sm83_hook_poke(rl_ctx *c, uint8_t *mem, uint16_t a, uint8_t v);
/**
 * @brief Runs the guest function at fn below sp with a, hl and de set from args (n of them, 0 to 3), returns its a and
 * puts its hl in *hl (when not NULL); every register is restored.
 */
RL_RUNTIME_API uint8_t rl_sm83_hook_call(rl_ctx *c, uint8_t *mem, uint64_t fn, uint64_t sp, const uint16_t *args,
                                         unsigned n, uint16_t *hl);

#endif

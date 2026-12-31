#ifndef RELIFT_ORBIS_PS_INPUTS_H
#define RELIFT_ORBIS_PS_INPUTS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { RL_PS_INPUT_BYTES = 1024 * 1024, RL_PS_INPUT_RANGES = 1024 };

typedef enum rl_ps_input_kind {
    RL_PS_LAUNCH = 1, RL_PS_DESCRIPTOR, RL_PS_CONSTANT, RL_PS_INDEX, RL_PS_VERTEX, RL_PS_TEXTURE,
    RL_PS_SHADER, RL_PS_WRITTEN, RL_PS_COLOR, RL_PS_DEPTH, RL_PS_STENCIL, RL_PS_METADATA
} rl_ps_input_kind;

/** @brief Launch uses the absolute PM4 register number times four. Other addresses are guest VAs. */
typedef struct rl_ps_input {
    rl_ps_input_kind kind;
    uint64_t address;
    size_t bytes;
} rl_ps_input;

typedef struct rl_ps_inputs rl_ps_inputs;

/** @brief One owner per draw epoch. NULL on allocation failure. Never a mapping or write witness. */
rl_ps_inputs *rl_ps_inputs_new(void);
void rl_ps_inputs_free(rl_ps_inputs *set);

/** @brief Supply the private destination of a successful read before any rewriting or reuse.
 * Never supply guest memory. A failed capture prevents sealing even a partial set.
 */
const char *rl_ps_inputs_add(rl_ps_inputs *set, rl_ps_input key, const void *observed);
const char *rl_ps_inputs_seal(rl_ps_inputs *set);

#ifdef RL_ORBIS_TEST_PIX1_INPUTSET
/** @brief Builder only. Borrow the new private bytes for a dependent read.
 * Never expose the borrow outside the builder until the set is sealed. */
const char *rl_ps_inputs_append(rl_ps_inputs *set, rl_ps_input key, const void *observed, const void **borrow);
#endif

/** @brief Only exact sealed observations. Borrowed, possibly unaligned bytes live until free. */
const char *rl_ps_inputs_get(const rl_ps_inputs *set, rl_ps_input key, const uint8_t **copy);

/** @brief A draw starts with an empty set or replays a sealed one. */
const char *rl_ps_inputs_begin(const rl_ps_inputs *set, bool *replay);
const char *rl_ps_inputs_restore(const rl_ps_inputs *set, rl_ps_input key, void *dst);

#endif

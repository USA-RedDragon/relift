/**
 * @file spirvval.h
 * @brief A check of every SPIR-V module the runtime makes, for builds with
 * RL_CHECKS: when RELIFT_SPIRV_VAL names a validator command (the test runner
 * sets it to spirv-val when that is on the path), each module is piped to it
 * before the device sees it, and an invalid one stops the process with the
 * validator's message, so a SPIR-V patcher cannot emit invalid code unnoticed.
 */
#ifndef RELIFT_CORE_SPIRVVAL_H
#define RELIFT_CORE_SPIRVVAL_H

#include <stddef.h>
#include <stdint.h>

/** @brief The environment variable that names the validator command, which reads the module on its standard input. */
#define RL_SPIRV_VAL_ENV "RELIFT_SPIRV_VAL"

/**
 * @brief Opt in to a validation cache in an existing trusted private directory (Linux desktop only).
 * RELIFT_SPIRV_VAL must be an absolute ELF executable path with no shell syntax, optionally followed by
 * ` --target-env vulkan1.3 -`. Other commands always validate. Exact module bytes, command, executable content and
 * the resolved paths and contents of its glibc startup dependencies select entries, along with LD_LIBRARY_PATH
 * (unset and empty are distinct). If dependency resolution is not supported or fails, always validate. Use this
 * only with a trusted validator and loader search path. Do not change the loader inputs during a check or use this
 * cache with validators whose results depend on runtime-loaded plugins.
 */
#define RL_SPIRV_VAL_CACHE_ENV "RELIFT_SPIRV_VAL_CACHE"

/**
 * @brief Pipes the n words at w to the validator RELIFT_SPIRV_VAL names and aborts with what's name when it rejects
 * them. Does nothing without RL_CHECKS, without the variable, or on hosts that cannot start a process.
 */
void rl_spirv_check(const uint32_t *w, size_t n, const char *what);

typedef enum rl_spirv_status {
    RL_SPIRV_VALID,
    RL_SPIRV_INVALID,
    RL_SPIRV_UNCHECKED,
} rl_spirv_status;

typedef rl_spirv_status (*rl_spirv_validator)(const uint32_t *w, size_t n, const char *cmd, char *msg, size_t cap);
void rl_spirv_set_validator(rl_spirv_validator fn);

#endif

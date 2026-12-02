/**
 * @file cpucheck.h
 * @brief The start check of a host build's CPU. A desktop build compiles its code for one CPU (`relift build
 * --cpu`, by default the building computer's own), which may use instruction set extensions another computer
 * lacks. The program's generated info file records the extensions the code may use (rl_cpu_build_info); before any
 * other code of the program runs, the check compares them with the running CPU and, when one is missing, stops
 * with a message in plain words that names the build's CPU, the missing extensions and how to rebuild. The check
 * itself is compiled for the baseline CPU of its architecture, so it runs anywhere.
 */
#ifndef RELIFT_CPUCHECK_H
#define RELIFT_CPUCHECK_H

#include <relift/abi_core.h>

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief The CPU a build was compiled for, as the generated info file records it. */
typedef struct rl_cpu_build {
    /** @brief The setting's value: a choice such as "this-computer" or "ryzen-3000", or a compiler CPU name. */
    const char *choice;
    /** @brief The choice in plain words: "AMD Ryzen 3000 or newer", or the computer the build was made on. */
    const char *name;
    /** @brief The compiler's name of the CPU, such as "znver1". */
    const char *cpu;
    /** @brief The extensions the code may use, lowercase ("avx2"). */
    const char *const *features;
    /** @brief How many features there are. */
    size_t count;
} rl_cpu_build;

/** @brief The build's CPU, defined by the program's generated info file (count 0 in a build with no check). */
extern const rl_cpu_build rl_cpu_build_info;

/**
 * @brief Whether the running CPU (and the system, for register state it must save) has the extension `feature`:
 * 1 yes, 0 no, -1 when this check does not know the name or cannot read it on this system. RELIFT_CPU_HIDE, a
 * comma-separated list of extensions, makes the check report those as missing, to test the message.
 */
RL_RUNTIME_API int rl_cpu_has(const char *feature);

/**
 * @brief Writes up to `cap` of the build's features the running CPU lacks to `out` (pointers into `b`) and returns
 * how many it lacks. An extension the check cannot read counts as present.
 */
RL_RUNTIME_API size_t rl_cpu_missing(const rl_cpu_build *b, const char **out, size_t cap);

/** @brief The running CPU's name as the CPU reports it ("AMD Ryzen 9 7950X 16-Core Processor"), or a plain fallback. */
RL_RUNTIME_API const char *rl_cpu_model(char *buf, size_t cap);

/**
 * @brief Writes the stop message for a build `b` on a CPU named `model` that lacks the `n` extensions `missing`,
 * and returns its length (as snprintf).
 */
RL_RUNTIME_API int rl_cpu_message(const rl_cpu_build *b, const char *const *missing, size_t n, const char *model,
                                  char *out, size_t cap);

/**
 * @brief The start check: when the running CPU lacks one of the extensions of `b`, writes the message to stderr,
 * shows it in a message box on a desktop with a window backend (not with RELIFT_VIDEO=headless), and ends the
 * program with status 1. Returns when
 * nothing is missing.
 */
RL_RUNTIME_API void rl_cpu_check(const rl_cpu_build *b);

#ifdef __cplusplus
}
#endif

#endif

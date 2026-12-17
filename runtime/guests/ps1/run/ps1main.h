/** @file ps1main.h
 * @brief Desktop entry point for a lifted PlayStation program.
 */
#ifndef RELIFT_PS1_MAIN_H
#define RELIFT_PS1_MAIN_H

#include <relift/abi_core.h>

/** @brief What the generated program passes to the PlayStation runner. */
typedef struct rl_ps1_program {
    const uint8_t *exe;
    size_t exe_len;
    const rl_unit *const *units;
    size_t unit_count;
    const char *title;
    const char *id;
    const char *disc_path;
} rl_ps1_program;

RL_RUNTIME_API int rl_ps1_main(const rl_ps1_program *p, int argc, char **argv);
#endif

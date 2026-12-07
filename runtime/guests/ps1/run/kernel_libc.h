/** @file kernel_libc.h @brief The kernel's C library calls (kernel_libc.c). */
#ifndef RL_PS1_KERNEL_LIBC_H
#define RL_PS1_KERNEL_LIBC_H

#include "ps1run.h"

#include <stdbool.h>
#include <stdint.h>

/** @brief Runs library call fn of vector cls ('A' or 'B'); true when it was one (the result is in $v0). */
bool ps1_kernel_libc(rl_ctx *c, char cls, uint32_t fn);

#endif

/**
 * @file mock_x86.h
 * @brief A stand-in for the x86 CPU layer (x86ctx.h) for the i386 Linux
 * layer's tests: a context that holds the registers, and a guest-code hook
 * the tests use to play the lifted program.
 */
#ifndef RL_LINUX_MOCK_X86_H
#define RL_LINUX_MOCK_X86_H

#include "x86ctx.h"

/** @brief Plays the guest code entered at entry (a signal handler): may call rl_int80 for the program's own system calls. */
typedef void mock_guest_fn(rl_ctx *c, uint8_t *mem, uint32_t entry);
/** @brief Sets what rl_x86_call_guest runs; NULL for nothing. */
void mock_set_guest(mock_guest_fn *fn);
/** @brief The registers of c, for the tests to set and read. */
rl_x86_regs *mock_regs(rl_ctx *c);

#endif

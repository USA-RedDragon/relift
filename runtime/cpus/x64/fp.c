/**
 * @file fp.c
 * @brief The floating-point operations of lifted x86-64 code: the IA-32 ones
 * (cpus/x86/fp.c) compiled against the x86-64 ABI header. They take and
 * give 128-bit values and touch no context.
 */
#define RL_FP_X64 1
#include "../x86/fp.c"

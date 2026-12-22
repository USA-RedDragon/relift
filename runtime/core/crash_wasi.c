/**
 * @file crash_wasi.c
 * @brief The crash reporter's OS hooks (crash.h) on WebAssembly: a module has no signals, no symbol table to look
 * addresses up in and no walkable native stack, so a report carries no frames; its text goes to stderr.
 */
#if defined(__wasi__)
#include "crash.h"

#include <stdio.h>

bool rl_crash_os_program_id(char *buf, size_t n, uintptr_t *base)
{
    (void)buf;
    (void)n;
    (void)base;
    return false;
}

bool rl_crash_os_symbolize(uintptr_t pc, char *buf, size_t n)
{
    (void)pc;
    (void)buf;
    (void)n;
    return false;
}

uintptr_t rl_crash_os_module_offset(const void *pc, const char **sym, uintptr_t *sym_off)
{
    if (sym)
        *sym = NULL;
    if (sym_off)
        *sym_off = 0;
    return (uintptr_t)pc;
}

int rl_crash_capture(uintptr_t *frames, int max)
{
    (void)frames;
    (void)max;
    return 0;
}

void rl_crash_os_write(const char *s, size_t n) { fwrite(s, 1, n, stderr); }
#endif

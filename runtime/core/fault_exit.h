#ifndef RELIFT_FAULT_EXIT_H
#define RELIFT_FAULT_EXIT_H

#include <unistd.h>

/** @brief Fatal POSIX signal/fault path. Pass fixed message bytes and their
 * length; a best-effort raw write replaces stdio. Never run runtime sinks,
 * acquire runtime locks or enter CRT cleanup from this context. */
static inline _Noreturn void rl_fault_fatal(int status, const char *message, size_t length)
{
    (void)write(STDERR_FILENO, message, length);
    _exit(status);
}

#endif

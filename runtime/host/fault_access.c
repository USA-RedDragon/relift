#include "core.h"

bool rl_fault_reports_exec_access(void)
{
#if defined(_WIN32) || ((defined(__linux__) || defined(__APPLE__)) && (defined(__x86_64__) || defined(__aarch64__)))
    return true;
#else
    return false;
#endif
}

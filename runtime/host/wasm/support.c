/** @file support.c
 * @brief Single-threaded WASI: no fault handlers and no guest thread placement (exit and the thread object come from core/thread.c).
 */
#include "core.h"
#include <stdlib.h>

bool rl_fault_reports_exec_access(void) { return false; }

void rl_fault_thread_init(void) {}

void rl_place_guest_thread(void) {}

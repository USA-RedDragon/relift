#include "gdbstub.h"
#include "gdbtrap.h"
#include <stdlib.h>

#if defined(RL_DEBUG_STUB)
#include "fault_exit.h"
static uint32_t rl_patch_trap(uint8_t *host, uint32_t value);
#include "../host/code_lock.h"
#include "../host/code_trap.h"

static bool try_patch(uint8_t *host, uint32_t value, uint32_t *original)
{
    patch_lock();
    bool ok = rl_host_trap_replace(host, value, original);
    patch_unlock();
    return ok;
}

static uint32_t rl_patch_trap(uint8_t *host, uint32_t value)
{
    uint32_t original;
    if (!try_patch(host, value, &original)) {
        static const char msg[] = "relift: gdb: cannot quiesce threads for a breakpoint\n";
        rl_signal_stop(msg, sizeof msg - 1);
    }
    return original;
}

bool rl_gdbtrap_try_arm(uint8_t *host, uint32_t *original) { return try_patch(host, TRAP_INSN, original); }
bool rl_gdbtrap_try_disarm(uint8_t *host, uint32_t original)
{
    uint32_t ignored;
    return try_patch(host, original, &ignored);
}

bool rl_gdbtrap_install(const rl_gdbtrap_hooks *hooks) { return rl_host_trap_install(hooks); }
uint32_t rl_gdbtrap_arm(uint8_t *host) { return rl_patch_trap(host, TRAP_INSN); }
void rl_gdbtrap_disarm(uint8_t *host, uint32_t orig) { (void)rl_patch_trap(host, orig); }
#endif

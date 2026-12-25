/**
 * @file sys.c
 * @brief The system intrinsics of CPL 0 code (relift-cpu-x86's system set:
 * x86.port_in, x86.port_out, x86.rdmsr, x86.wrmsr and x86.sys) and their
 * hooks. Not tied to a guest: a guest layer with ring-0 code installs the
 * hooks its machine needs; one that installs none gets a stop report naming
 * the instruction, never a made-up value.
 */
#include "x86.h"

#include <stdio.h>

static rl_x86_sys_hooks g_hooks;

void rl_x86_set_sys_hooks(const rl_x86_sys_hooks *hooks)
{
    if (hooks)
        g_hooks = *hooks;
    else
        g_hooks = (rl_x86_sys_hooks){ 0 };
}

static void stop(rl_ctx *c, const char *what, uint64_t a, uint64_t b)
{
    fprintf(stderr, "relift: %s (0x%llx, 0x%llx) at eip 0x%08x: the guest layer installs no hook for it\n", what,
            (unsigned long long)a, (unsigned long long)b, c->pc);
    rl_guest_fatal(c, "system", "%s is not handled", what);
}

uint32_t rl_x86_port_in(rl_ctx *c, uint32_t port, unsigned bits)
{
    if (g_hooks.port_in)
        return g_hooks.port_in(c, (uint16_t)port, bits);
    stop(c, "port input", port, bits);
    return 0;
}

void rl_x86_port_out(rl_ctx *c, uint32_t port, uint32_t value, unsigned bits)
{
    if (g_hooks.port_out) {
        g_hooks.port_out(c, (uint16_t)port, value, bits);
        return;
    }
    stop(c, "port output", port, value);
}

uint64_t rl_x86_rdmsr(rl_ctx *c, uint32_t msr)
{
    if (g_hooks.rdmsr)
        return g_hooks.rdmsr(c, msr);
    stop(c, "rdmsr", msr, 0);
    return 0;
}

void rl_x86_wrmsr(rl_ctx *c, uint32_t msr, uint64_t value)
{
    if (g_hooks.wrmsr) {
        g_hooks.wrmsr(c, msr, value);
        return;
    }
    stop(c, "wrmsr", msr, value);
}

uint64_t rl_x86_sys(rl_ctx *c, uint8_t *mem, unsigned op, uint64_t a, uint64_t b)
{
    static const char *const names[] = { "hlt",       "mov from cr",   "mov to cr", "system instruction", "invlpg",
                                         "sgdt/sidt", "lgdt/lidt",     "lldt/ltr",  "system instruction", "system instruction",
                                         "far transfer" };
    if (g_hooks.sys)
        return g_hooks.sys(c, mem, op, a, b);
    stop(c, op < sizeof names / sizeof names[0] ? names[op] : "system instruction", a, b);
    return 0;
}

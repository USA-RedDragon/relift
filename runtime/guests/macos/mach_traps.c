/**
 * @file mach_traps.c
 * @brief The port traps of xnu's mach_trap_table (osfmk/ipc/mach_kernelrpc.c and kern/ipc_tt.c): each _kernelrpc
 * trap checks that its target names the calling task, else MACH_SEND_INVALID_DEST, reads and writes its pointer
 * arguments in guest memory (KERN_MEMORY_ERROR when it cannot), and calls the name space (mach_space.c). The arguments
 * are the trap's registers as svc.c and x64.c pass them, one 64-bit value each.
 */
#include "mach_ipc.h"

#include <string.h>

enum {
    KERN_MEMORY_ERROR = 10,
    PORT_INFO_MAX = 17,
    OPTIONS_SIZE = 24,
};

static bool self(uint64_t target) { return mac_ipc_is_self_task((uint32_t)target); }

static uint64_t put_name(uint64_t at, int32_t kr, uint32_t name)
{
    if (kr)
        return (uint32_t)kr;
    return mac_copyout(at, &name, 4) ? 0 : KERN_MEMORY_ERROR;
}

uint64_t mac_t_port_allocate(rl_ctx *c, const uint64_t a[8])
{
    (void)c;
    if (!self(a[0]))
        return MAC_SEND_INVALID_DEST;
    uint32_t name = 0;
    int32_t kr = mac_ipc_allocate((uint32_t)a[1], &name);
    return put_name(a[2], kr, name);
}

uint64_t mac_t_port_deallocate(rl_ctx *c, const uint64_t a[8])
{
    (void)c;
    return self(a[0]) ? (uint32_t)mac_ipc_deallocate((uint32_t)a[1]) : MAC_SEND_INVALID_DEST;
}

uint64_t mac_t_port_mod_refs(rl_ctx *c, const uint64_t a[8])
{
    (void)c;
    if (!self(a[0]))
        return MAC_SEND_INVALID_DEST;
    return (uint32_t)mac_ipc_mod_refs((uint32_t)a[1], (uint32_t)a[2], (int32_t)a[3]);
}

uint64_t mac_t_port_move_member(rl_ctx *c, const uint64_t a[8])
{
    (void)c;
    return self(a[0]) ? (uint32_t)mac_ipc_move_member((uint32_t)a[1], (uint32_t)a[2]) : MAC_SEND_INVALID_DEST;
}

uint64_t mac_t_port_insert_right(rl_ctx *c, const uint64_t a[8])
{
    (void)c;
    if (!self(a[0]))
        return MAC_SEND_INVALID_DEST;
    return (uint32_t)mac_ipc_insert_right((uint32_t)a[1], (uint32_t)a[2], (uint32_t)a[3]);
}

uint64_t mac_t_port_insert_member(rl_ctx *c, const uint64_t a[8])
{
    (void)c;
    return self(a[0]) ? (uint32_t)mac_ipc_insert_member((uint32_t)a[1], (uint32_t)a[2]) : MAC_SEND_INVALID_DEST;
}

uint64_t mac_t_port_extract_member(rl_ctx *c, const uint64_t a[8])
{
    (void)c;
    return self(a[0]) ? (uint32_t)mac_ipc_extract_member((uint32_t)a[1], (uint32_t)a[2]) : MAC_SEND_INVALID_DEST;
}

uint64_t mac_t_port_construct(rl_ctx *c, const uint64_t a[8])
{
    (void)c;
    if (!self(a[0]))
        return MAC_SEND_INVALID_DEST;
    uint8_t opt[OPTIONS_SIZE];
    if (!mac_copyin(opt, a[1], sizeof opt))
        return KERN_MEMORY_ERROR;
    uint32_t name = 0;
    int32_t kr = mac_ipc_construct(opt, a[2], &name);
    if (kr)
        return (uint32_t)kr;
    if (mac_copyout(a[3], &name, 4))
        return 0;
    return KERN_MEMORY_ERROR;
}

uint64_t mac_t_port_destruct(rl_ctx *c, const uint64_t a[8])
{
    (void)c;
    if (!self(a[0]))
        return MAC_SEND_INVALID_DEST;
    return (uint32_t)mac_ipc_destruct((uint32_t)a[1], (int32_t)a[2], a[3]);
}

uint64_t mac_t_port_get_attributes(rl_ctx *c, const uint64_t a[8])
{
    (void)c;
    if (!self(a[0]))
        return MAC_SEND_INVALID_DEST;
    uint32_t count = 0, info[PORT_INFO_MAX] = { 0 };
    if (!mac_copyin(&count, a[4], 4))
        return KERN_MEMORY_ERROR;
    if (count > PORT_INFO_MAX)
        count = PORT_INFO_MAX;
    int32_t kr = mac_ipc_get_attributes((uint32_t)a[1], (int32_t)a[2], info, &count);
    if (kr)
        return (uint32_t)kr;
    if (!mac_copyout(a[4], &count, 4))
        return KERN_MEMORY_ERROR;
    if (count && !mac_copyout(a[3], info, count * 4ull))
        return KERN_MEMORY_ERROR;
    return 0;
}

uint64_t mac_t_port_guard(rl_ctx *c, const uint64_t a[8])
{
    (void)c;
    if (!self(a[0]))
        return MAC_SEND_INVALID_DEST;
    return (uint32_t)mac_ipc_guard((uint32_t)a[1], a[2], (uint32_t)a[3] ? 1 : 0);
}

uint64_t mac_t_port_unguard(rl_ctx *c, const uint64_t a[8])
{
    (void)c;
    return self(a[0]) ? (uint32_t)mac_ipc_unguard((uint32_t)a[1], a[2]) : MAC_SEND_INVALID_DEST;
}

uint64_t mac_t_port_type(rl_ctx *c, const uint64_t a[8])
{
    (void)c;
    if (!self(a[0]))
        return MAC_SEND_INVALID_DEST;
    uint32_t type = 0;
    int32_t kr = mac_ipc_type((uint32_t)a[1], &type);
    if (kr)
        return (uint32_t)kr;
    return mac_copyout(a[2], &type, 4) ? 0 : KERN_MEMORY_ERROR;
}

uint64_t mac_t_reply_port(rl_ctx *c, const uint64_t a[8])
{
    (void)c;
    (void)a;
    return mac_ipc_reply_port();
}

uint64_t mac_t_special_reply_port(rl_ctx *c, const uint64_t a[8])
{
    (void)c;
    (void)a;
    return mac_ipc_special_reply_port();
}

uint64_t mac_t_task_self(rl_ctx *c, const uint64_t a[8])
{
    (void)c;
    (void)a;
    return mac_ipc_copyout_kernel_send(MAC_NAME_TASK);
}

uint64_t mac_t_thread_self(rl_ctx *c, const uint64_t a[8])
{
    (void)c;
    (void)a;
    return mac_ipc_copyout_kernel_send(MAC_NAME_THREAD);
}

uint64_t mac_t_host_self(rl_ctx *c, const uint64_t a[8])
{
    (void)c;
    (void)a;
    return mac_ipc_copyout_kernel_send(MAC_NAME_HOST);
}
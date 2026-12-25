/**
 * @file mach_misc.c
 * @brief The Mach traps that belong to no other part of the layer, as the Mac answers an ordinary process (oracle
 * traps2.c, traps3.c and misc2.c on Mac14,3, macOS 26.4.1, arm64 and x86_64 under Rosetta): the dyld notification ports
 * (13), activity ids (43), the pid conversions (44, 45, 46, 96), the swap and backing-store calls an unprivileged
 * process is refused (48, 49, 51 to 53), pfz_exit (58), the deferred reclamation accounting (63) and the IOKit user
 * client trap (100). A process is the only one relift runs, so the conversions answer for its own pid and refuse every
 * other, as the Mac refuses a pid the caller may not reach.
 */
#include "mhost.h"
#include "mig_req.h"

#include <stdatomic.h>

enum {
    KERN_NO_SPACE = 3,
    KERN_INVALID_ARGUMENT = 4,
    KERN_FAILURE = 5,
    EFAULT_KR = 14,
    MACX_ENOTSUP = 45,
    MACX_SWAPOFF = 53,
    SEND_INVALID_DEST = 0x10000003,
    ACTIVITY_ID_COUNT_MAX = 16,
    NOTIFY_MAX = 8,
    SPECIAL_NAME = 3,
    SPECIAL_DEBUG = 10,
    OPAQUE_NAME = 1,
};

#define IO_BAD_ARGUMENT 0xe00002c2u

/**
 * @brief task_dyld_process_info_notify_get_trap (13): names_addr and the in-out count at names_count_addr. The
 * registered ports still alive (task_dyld_process_info_notify_register) come out as new send rights, their names
 * copied out with the count; a count of 0 is KERN_NO_SPACE, too few slots KERN_NO_SPACE with nothing written, a null
 * address KERN_INVALID_ARGUMENT.
 */
/// coverage: macos/mach-traps 13
uint64_t mac_t_dyld_notify_get(rl_ctx *c, const uint64_t a[8])
{
    (void)c;
    if (!a[0] || !a[1])
        return KERN_INVALID_ARGUMENT;
    uint32_t room = 0;
    if (!mac_copyin(&room, a[1], 4))
        return EFAULT_KR;
    if (!room)
        return KERN_NO_SPACE;
    mac_right r[NOTIFY_MAX];
    uint32_t n = mac_task_dyld_notify(r, NOTIFY_MAX);
    if (n > NOTIFY_MAX)
        n = NOTIFY_MAX;
    uint32_t names[NOTIFY_MAX];
    for (uint32_t i = 0; i < n; i++)
        names[i] = mac_ipc_copyout(r[i]);
    if (room < n) {
        for (uint32_t i = 0; i < n; i++)
            mac_ipc_deallocate(names[i]);
        return KERN_NO_SPACE;
    }
    if ((n && !mac_copyout(a[0], names, 4ull * n)) || !mac_copyout(a[1], &n, 4))
        return EFAULT_KR;
    return 0;
}

static _Atomic uint64_t g_activity = 1;

/** @brief mach_generate_activity_id (43): count ids (1 to 16) taken from the counter, the first copied out; the
 * target port is not looked at. A bad address answers the copyout's EFAULT after the ids are taken, as xnu does. */
/// coverage: macos/mach-traps 43
uint64_t mac_t_activity_id(rl_ctx *c, const uint64_t a[8])
{
    (void)c;
    int32_t count = (int32_t)a[1];
    if (count <= 0 || count > ACTIVITY_ID_COUNT_MAX)
        return KERN_INVALID_ARGUMENT;
    uint64_t id = atomic_fetch_add(&g_activity, (uint64_t)count);
    return mac_copyout(a[2], &id, 8) ? 0 : EFAULT_KR;
}

static bool own_pid(uint64_t pid) { return (int32_t)pid == (int32_t)mh_pid(); }

static uint64_t port_out(uint64_t at, uint32_t name, uint64_t kr)
{
    mac_copyout(at, &name, 4);
    return kr;
}

/** @brief task_name_for_pid (44): the task's name port (TASK_NAME_PORT's name) for its own pid. */
/// coverage: macos/mach-traps 44
uint64_t mac_t_task_name_for_pid(rl_ctx *c, const uint64_t a[8])
{
    (void)c;
    if (!mac_ipc_is_self_task((uint32_t)a[0]) || !own_pid(a[1]))
        return port_out(a[2], 0, KERN_FAILURE);
    return port_out(a[2], mac_ipc_copyout(mac_task_special(SPECIAL_NAME)), 0);
}

/** @brief task_for_pid (45): another reference to the task's own port for its own pid. */
/// coverage: macos/mach-traps 45
uint64_t mac_t_task_for_pid(rl_ctx *c, const uint64_t a[8])
{
    (void)c;
    if (!mac_ipc_is_self_task((uint32_t)a[0]) || !own_pid(a[1]))
        return port_out(a[2], 0, KERN_FAILURE);
    return port_out(a[2], mac_ipc_copyout_kernel_send((uint32_t)a[0]), 0);
}

/** @brief pid_for_task (46): getpid for the task or its name port, else KERN_FAILURE with -1 written. */
/// coverage: macos/mach-traps 46
uint64_t mac_t_pid_for_task(rl_ctx *c, const uint64_t a[8])
{
    (void)c;
    uint64_t id = 0;
    mac_ko ko = mac_ipc_kobject((uint32_t)a[0], &id);
    bool ok = ko == MAC_KO_TASK || (ko == MAC_KO_OPAQUE && id == OPAQUE_NAME);
    int32_t pid = ok ? (int32_t)mh_pid() : -1;
    mac_copyout(a[1], &pid, 4);
    return ok ? 0 : KERN_FAILURE;
}

/** @brief debug_control_port_for_pid (96): the task's debug-control special port for its own pid. */
/// coverage: macos/mach-traps 96
uint64_t mac_t_debug_port_for_pid(rl_ctx *c, const uint64_t a[8])
{
    (void)c;
    if (!mac_ipc_is_self_task((uint32_t)a[0]) || !own_pid(a[1]))
        return port_out(a[2], 0, KERN_FAILURE);
    return port_out(a[2], mac_ipc_copyout(mac_task_special(SPECIAL_DEBUG)), 0);
}

/** @brief macx_swapon (48), macx_triggers (51), macx_backing_store_suspend (52) and _recovery (53): ENOTSUP, and
 * macx_swapoff (49) 53, whatever the arguments, as the Mac answers a process. */
/// coverage: macos/mach-traps 48 51 52 53
uint64_t mac_t_macx(rl_ctx *c, const uint64_t a[8])
{
    (void)c;
    (void)a;
    return MACX_ENOTSUP;
}

/// coverage: macos/mach-traps 49
uint64_t mac_t_macx_swapoff(rl_ctx *c, const uint64_t a[8])
{
    (void)c;
    (void)a;
    return MACX_SWAPOFF;
}

/** @brief pfz_exit (58): leaving the preemption-free zone; nothing to do, KERN_SUCCESS. */
/// coverage: macos/mach-traps 58
uint64_t mac_t_pfz_exit(rl_ctx *c, const uint64_t a[8])
{
    (void)c;
    (void)a;
    return 0;
}

/**
 * @brief mach_vm_reclaim_update_kernel_accounting_trap (63): target, bytes_reclaimed_out, next_deadline_out. The
 * target must be the task's port (MACH_SEND_INVALID_DEST), both addresses set (KERN_INVALID_ARGUMENT); a task without a
 * deferred reclamation ring is KERN_NOT_FOUND. The deadline is the last sample plus the 10 s sampling period, a sample
 * taken when the period has run out.
 */
/// coverage: macos/mach-traps 63
uint64_t mac_t_reclaim_account(rl_ctx *c, const uint64_t a[8])
{
    (void)c;
    if (!mac_ipc_is_self_task((uint32_t)a[0]))
        return SEND_INVALID_DEST;
    if (!a[1] || !a[2])
        return KERN_INVALID_ARGUMENT;
    uint64_t bytes = 0, deadline = 0;
    int32_t kr = mac_vm_reclaim_account(&bytes, &deadline);
    if (!kr) {
        mac_copyout(a[1], &bytes, 8);
        mac_copyout(a[2], &deadline, 8);
    }
    return (uint64_t)(uint32_t)kr;
}

/** @brief iokit_user_client_trap (100): the connection named in the first argument is no IOKit user client (the layer
 * makes none), so it is kIOReturnBadArgument, sign-extended as the Mac returns it. */
/// coverage: macos/mach-traps 100
uint64_t mac_t_iokit_user_client(rl_ctx *c, const uint64_t a[8])
{
    (void)c;
    (void)a;
    return (uint64_t)(int64_t)(int32_t)IO_BAD_ARGUMENT;
}

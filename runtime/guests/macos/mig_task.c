/**
 * @file mig_task.c
 * @brief The task MIG subsystem (routines 3400 to 3465) sent to the task port, as xnu-12377's task.c, ipc_tt.c and
 * task_policy.c answer an unprivileged process, in the reply layouts libSystem's stubs expect (task.defs, pack 4).
 * Every answer was measured on the Mac (oracle task1.c on Mac14,3, macOS 26.4.1): task_info's flavors and the counts
 * each accepts and returns, task_threads' out-of-line port array, the special ports a process may read and set, the
 * exception actions grouped by port, behavior and flavor as task_get_exception_ports groups them, the task and QoS
 * policies, the dyld registration routines, the identity token, and the routines the Mac answers with an error. The
 * generated server's checks come first: a wrong size or complex bit is MIG_BAD_ARGUMENTS, a wrong descriptor
 * MIG_TYPE_ERROR.
 */
#include "mac_priv.h"
#include "mach_ipc.h"
#include "mhost.h"
#include "mig_req.h"

#include <stdlib.h>
#include <string.h>

enum {
    KERN_INVALID_ADDRESS = 1,
    KERN_PROTECTION_FAILURE = 2,
    KERN_INVALID_ARGUMENT = 4,
    KERN_FAILURE = 5,
    KERN_RESOURCE_SHORTAGE = 6,
    KERN_NO_ACCESS = 8,
    KERN_INVALID_RIGHT = 17,
    KERN_INVALID_POLICY = 28,
    KERN_NOT_SUPPORTED = 46,
    KERN_DENIED = 53,
    INFO_MAX = 94,
    POLICY_MAX = 16,
    SPECIAL_MAX = 13,
    NOTIFY_MAX = 8,
    DYLD_IMAGE_INFO = 40,
    OPAQUE_NAME = 1,
    OPAQUE_INSPECT = 2,
    OPAQUE_READ = 3,
    OPAQUE_ACCESS = 4,
    OPAQUE_DEBUG = 5,
    OPAQUE_TOKEN = 6,
    OPAQUE_CRASH = 7,
    CRASH_MASK = 0x2800,
    CRASH_BEHAVIOR = (int32_t)0xa0000004,
    BEHAVIOR_CODES = (int32_t)0x80000000,
    BEHAVIOR_BACKTRACE = 0x20000000,
};

/** @brief dyld_all_image_infos' size on the Mac (TASK_DYLD_INFO, format TASK_DYLD_ALL_IMAGE_INFO_64). */
#define MAC_DYLD_INFOS_SIZE 0x170u
/** @brief The task's address-space ceiling as TASK_VM_INFO's max_address gives it. */
#if defined(RL_MAC_X64)
#define MAC_VM_MAX 0x00007ffffffff000ull
#else
#define MAC_VM_MAX 0x00007ffffe000000ull
#endif

/**
 * @brief What the kernel keeps for the task: its special ports (the host, name, bootstrap, inspect, read, access and
 * debug-control ports a process starts with, the ones it may replace), the three mach_ports_register slots (slot 0
 * the bootstrap port, as launchd leaves it), the exception actions, the role and QoS policies, the EXC_GUARD
 * behavior, the dyld notification ports, the task's random UUID and its suspend count. An arm64 process starts with
 * the crash reporter's handler for EXC_RESOURCE and EXC_CORPSE_NOTIFY (protected identity with codes and backtrace,
 * ARM_THREAD_STATE), which relift stands in for with a kernel port nothing is sent to; an x86_64 process under Rosetta
 * starts with none.
 */
static struct {
    bool ready;
    mac_right special[SPECIAL_MAX];
    mac_right registered[3];
    mac_exc exc;
    int32_t role;
    uint32_t qos[2];
    uint32_t base_qos[2];
    uint32_t guard_behavior;
    mac_right notify[NOTIFY_MAX];
    uint8_t uuid[16];
    uint32_t suspend;
} T;

static mac_right copy_name(uint32_t name)
{
    mac_right r = { 0, 0 };
    if (mac_ipc_copyin(name, MAC_MSGT_COPY_SEND, &r))
        r.port = 0;
    return r;
}

static mac_right kernel_right(mac_ko ko, uint64_t id)
{
    mac_right r = { 0, 0 };
    uint32_t name = mac_ipc_kernel_send(ko, id);
    if (name && mac_ipc_copyin(name, MAC_MSGT_MOVE_SEND, &r))
        r.port = 0;
    return r;
}

static void task_ready(void)
{
    if (T.ready)
        return;
    memset(&T, 0, sizeof T);
    T.ready = true;
    T.special[2] = copy_name(MAC_NAME_HOST);
    T.special[3] = kernel_right(MAC_KO_OPAQUE, OPAQUE_NAME);
    T.special[4] = copy_name(MAC_NAME_BOOTSTRAP);
    T.special[5] = kernel_right(MAC_KO_OPAQUE, OPAQUE_INSPECT);
    T.special[6] = kernel_right(MAC_KO_OPAQUE, OPAQUE_READ);
    T.special[9] = kernel_right(MAC_KO_OPAQUE, OPAQUE_ACCESS);
    T.special[10] = kernel_right(MAC_KO_OPAQUE, OPAQUE_DEBUG);
    T.registered[0] = copy_name(MAC_NAME_BOOTSTRAP);
    T.exc.used = true;
#if !defined(RL_MAC_X64)
    mac_right crash = kernel_right(MAC_KO_OPAQUE, OPAQUE_CRASH);
    for (int i = 1; i < EXC_TYPES; i++)
        if (CRASH_MASK & (1 << i)) {
            T.exc.port[i] = mac_ipc_right_copy(crash);
            T.exc.behavior[i] = CRASH_BEHAVIOR;
            T.exc.flavor[i] = 1;
        }
    mac_ipc_right_drop(crash);
#endif
    if (!rl_host_random(T.uuid, sizeof T.uuid))
        memset(T.uuid, 0x5a, sizeof T.uuid);
}

void mac_mig_task_forget(void) { memset(&T, 0, sizeof T); }

mac_right mac_task_special(uint32_t which) { return which < SPECIAL_MAX ? mac_ipc_right_copy(T.special[which]) : (mac_right){ 0, 0 }; }

uint32_t mac_task_suspended(void) { return T.suspend; }

static void swap_right(mac_right *slot, mac_right r)
{
    mac_right old = *slot;
    *slot = r;
    mac_ipc_right_drop(old);
}

static uint32_t simple(req *q, int32_t kr) { return ret_only(q, kr); }

/** @brief A reply of an integer array with its count: NDR, the return code, the count, the n words. */
static uint32_t array_reply(req *q, const uint32_t *w, uint32_t n)
{
    head(q, 40 + 4 * n, false);
    put_ndr(q->b + HDR);
    wr32(q, BODY, 0);
    wr32(q, 36, n);
    memcpy(q->b + 40, w, 4 * n);
    return 40 + 4 * n;
}

/** @brief The task's mapped bytes, its map entries and its lowest mapped address (the guest map's blocks). */
static void vm_usage(uint64_t *size, uint32_t *regions, uint64_t *lo)
{
    *size = 0;
    *regions = 0;
    *lo = 0;
    rl_vm *vm = &mac.vm;
    if (!vm->blocks)
        return;
    pthread_mutex_lock(&vm->lock);
    for (uint32_t i = 0; i < vm->count; i++) {
        const rl_vm_block *b = &vm->blocks[i];
        if (b->perm == RL_VM_NONE)
            continue;
        if (!*regions)
            *lo = b->addr;
        *size += b->size;
        (*regions)++;
    }
    pthread_mutex_unlock(&vm->lock);
}

static void put64(uint32_t *w, uint32_t at, uint64_t v)
{
    w[at] = (uint32_t)v;
    w[at + 1] = (uint32_t)(v >> 32);
}

/** @brief The process's CPU times in microseconds (user, system). */
static void cpu_times(uint64_t *user, uint64_t *sys)
{
    if (mh_cpu_times(false, user, sys) != 0)
        *user = *sys = 0;
}

static uint64_t abs_ticks(uint64_t us) { return us * (mac_tick_hz() / 1000000u); }

/**
 * @brief task_info (3405; flavor at 32, count at 36): each flavor as the Mac answers it, with the count it needs at
 * least (KERN_INVALID_ARGUMENT below it) and the count it returns; an x86_64 process gets TASK_BASIC_INFO_64 (5) in
 * its 10-word form. Sizes are the guest map's mapped bytes (relift
 * keeps no residency, so the resident size is the mapped size); times are the host process's CPU times; event and
 * kernel-memory counters are 0. The power flavors return the count asked for, as xnu leaves it unchanged.
 */
/// coverage: macos/mig 3405
static uint32_t task_info(req *q)
{
    int32_t flavor = (int32_t)rd32(q, BODY);
    uint32_t cnt = rd32(q, 36);
    if (cnt > INFO_MAX)
        cnt = INFO_MAX;
    uint32_t w[INFO_MAX];
    memset(w, 0, sizeof w);
    uint64_t vsize = 0, lo = 0, user = 0, sys = 0;
    uint32_t regions = 0, need = 0, n = 0;
    vm_usage(&vsize, &regions, &lo);
    cpu_times(&user, &sys);
    mh_identity ids;
    memset(&ids, 0, sizeof ids);
    switch (flavor) {
    case 1:
        need = n = 8;
        put64(w, 0, abs_ticks(user));
        put64(w, 2, abs_ticks(sys));
        put64(w, 4, abs_ticks(user));
        put64(w, 6, abs_ticks(sys));
        break;
    case 2:
    case 25:
        need = n = 8;
        break;
    case 3:
        need = n = 4;
        w[0] = (uint32_t)(user / 1000000u);
        w[1] = (uint32_t)(user % 1000000u);
        w[2] = (uint32_t)(sys / 1000000u);
        w[3] = (uint32_t)(sys % 1000000u);
        break;
#if defined(RL_MAC_X64)
    case 5:
        need = n = 10;
        w[0] = T.suspend;
        put64(w, 1, vsize);
        put64(w, 3, vsize);
        w[9] = 1;
        break;
#else
    case 5:
#endif
    case 4:
    case 6:
        need = n = 8;
        w[0] = T.suspend;
        w[1] = (uint32_t)vsize;
        w[2] = (uint32_t)vsize;
        w[7] = 1;
        break;
    case 7:
        need = n = 8;
        break;
    case 10:
        need = n = 1;
        w[0] = 31;
        break;
    case 13:
    case 15:
        if (mh_ids(&ids) != 0)
            return simple(q, KERN_FAILURE);
        need = n = flavor == 13 ? 2 : 8;
        if (flavor == 13) {
            w[0] = ids.euid;
            w[1] = ids.egid;
        } else {
            uint32_t t[8] = { ids.ruid, ids.euid, ids.egid, ids.ruid, ids.rgid, ids.pid, ids.sid, 1 };
            memcpy(w, t, sizeof t);
        }
        break;
    case 16:
        need = n = 4;
        break;
    case 17: {
        need = 4;
        n = cnt >= 5 ? 5 : 4;
        uint64_t at = mac_dyld_images();
        put64(w, 0, at);
        put64(w, 2, at ? MAC_DYLD_INFOS_SIZE : 0);
        w[4] = 1;
        break;
    }
    case 18:
        need = n = 10;
        w[0] = T.suspend;
        put64(w, 1, vsize);
        put64(w, 3, vsize);
        w[9] = 1;
        break;
    case 19:
        need = n = 16;
        memcpy(w, T.uuid, sizeof T.uuid);
        break;
    case 20:
        need = n = 12;
        put64(w, 0, vsize);
        put64(w, 2, vsize);
        put64(w, 4, vsize);
        w[10] = 1;
        w[11] = T.suspend;
        break;
    case 21:
    case 26:
        need = flavor == 21 ? 12 : 22;
        n = cnt;
        put64(w, 0, abs_ticks(user));
        put64(w, 2, abs_ticks(sys));
        break;
    case 22:
    case 23: {
        static const uint8_t revs[] = { 93, 89, 87, 86, 84, 42, 38, 36 };
        need = 36;
        for (unsigned i = 0; i < sizeof revs; i++)
            if (cnt >= revs[i]) {
                n = revs[i];
                break;
            }
        put64(w, 0, vsize);
        w[2] = regions;
        w[3] = (uint32_t)MAC_PAGE;
        put64(w, 4, vsize);
        put64(w, 6, vsize);
        put64(w, 12, vsize);
        put64(w, 14, vsize);
        put64(w, 36, vsize);
        put64(w, 38, lo);
        put64(w, 40, MAC_VM_MAX);
        put64(w, 42, vsize);
        break;
    }
    case 28:
        need = n = 1;
        w[0] = 3;
        break;
    case 32:
        need = n = 1;
        break;
    case 33:
        need = n = 1;
        w[0] = 0x103;
        break;
    case 11:
    case 12:
        return simple(q, KERN_INVALID_POLICY);
    case 27:
    case 29:
    case 30:
    case 31:
        return simple(q, KERN_NOT_SUPPORTED);
    default:
        return simple(q, KERN_INVALID_ARGUMENT);
    }
    if (cnt < need)
        return simple(q, KERN_INVALID_ARGUMENT);
    return array_reply(q, w, n);
}

/**
 * @brief task_threads (3402): an out-of-line array of send rights, one per thread of the task, moved to the caller
 * (each a new user reference under the name the space has for the thread's port), as the Mac's reply lays it out.
 */
/// coverage: macos/mig 3402
static uint32_t task_threads(req *q)
{
    mac_right r[64];
    uint32_t n = mac_thread_ports(r, 64);
    if (n > 64)
        n = 64;
    uint32_t names[64];
    uint64_t at = 0;
    bool fit = fits(q, 56);
    for (uint32_t i = 0; i < n; i++) {
        if (fit)
            names[i] = mac_ipc_copyout(r[i]);
        else
            mac_ipc_right_drop(r[i]);
    }
    if (fit && n)
        at = mac_alloc(4 * n, 3);
    if (at && !mac_copyout(at, names, 4 * n))
        at = 0;
    head(q, 56, true);
    wr32(q, HDR, 1);
    wr64(q, 28, at);
    q->b[36] = 1;
    q->b[37] = 1;
    q->b[38] = MAC_MSGT_MOVE_SEND;
    q->b[39] = DESC_OOL_PORTS;
    wr32(q, 40, at ? n : 0);
    put_ndr(q->b + 44);
    wr32(q, 52, at ? n : 0);
    return 56;
}

/** @brief mach_ports_register (3403): three port descriptors whose rights replace the registered ones. */
/// coverage: macos/mig 3403
static uint32_t ports_register(req *q)
{
    if (!(rd32(q, 0) & (uint32_t)BITS_COMPLEX) || q->ndesc != 3 || q->len != 64)
        return fail(q, MIG_BAD_ARGUMENTS);
    for (uint32_t i = 0; i < 3; i++)
        if (q->b[28 + 12 * i + 11] != DESC_PORT)
            return fail(q, MIG_TYPE_ERROR);
    for (uint32_t i = 0; i < 3 && i < q->nr; i++)
        swap_right(&T.registered[i], q->r[i]);
    q->nr = 0;
    return simple(q, 0);
}

/** @brief mach_ports_lookup (3404): a copy of each registered right in three port descriptors (name 0 for none). */
/// coverage: macos/mig 3404
static uint32_t ports_lookup(req *q)
{
    bool fit = fits(q, 64);
    head(q, 64, true);
    wr32(q, HDR, 3);
    for (uint32_t i = 0; i < 3; i++) {
        mac_right r = mac_ipc_right_copy(T.registered[i]);
        uint32_t name = 0;
        if (fit)
            name = mac_ipc_copyout(r);
        else
            mac_ipc_right_drop(r);
        uint32_t d[3] = { name, 0, (uint32_t)MAC_MSGT_MOVE_SEND << 16 };
        memcpy(q->b + 28 + 12 * i, d, sizeof d);
    }
    return 64;
}

/**
 * @brief task_suspend (3407) and task_suspend2 (3436) of the calling task: the suspend count goes up, every other
 * thread is kicked and the call waits until each has stopped running guest code (xnu's task_wait), and every thread,
 * the caller too, parks at its next preemption check or trap return until the task is resumed; with only the
 * calling thread running nothing ever resumes it, as on the Mac (oracle: the process stays stopped until killed).
 */
/// coverage: macos/mig 3407 3436
static uint32_t task_suspend(req *q)
{
    T.suspend++;
    mac_thread_pending(1);
    mac_thread_stop_others();
    return simple(q, 0);
}

/** @brief task_resume (3408): KERN_FAILURE when the task is not suspended, else one count fewer. */
/// coverage: macos/mig 3408
static uint32_t task_resume(req *q)
{
    if (!T.suspend)
        return simple(q, KERN_FAILURE);
    T.suspend--;
    mac_thread_pending(-1);
    mac_thread_wake();
    return simple(q, 0);
}

/**
 * @brief task_get_special_port (3409; which at 32) as the Mac answers an ordinary process: the kernel port
 * KERN_DENIED, the host, name, bootstrap, inspect, read, access and debug-control ports a send right (or the right
 * the task set in their place), any other KERN_INVALID_ARGUMENT. The name, inspect, read, access and debug ports are
 * kernel ports that answer no routine yet.
 */
/// coverage: macos/mig 3409
static uint32_t get_special(req *q)
{
    int32_t which = (int32_t)rd32(q, BODY);
    if (which == 1)
        return simple(q, KERN_DENIED);
    static const bool readable[SPECIAL_MAX] = { [2] = 1, [3] = 1, [4] = 1, [5] = 1, [6] = 1, [9] = 1, [10] = 1 };
    if (which < 0 || which >= SPECIAL_MAX || !readable[which])
        return simple(q, KERN_INVALID_ARGUMENT);
    return port_reply(q, mac_ipc_right_copy(T.special[which]));
}

/**
 * @brief task_set_special_port (3410; a port descriptor, which at 48): the bootstrap and debug-control ports are the
 * ones an ordinary process may replace (a null right clears it); the kernel, host and access ports are KERN_NO_ACCESS,
 * any other KERN_INVALID_ARGUMENT.
 */
/// coverage: macos/mig 3410
static uint32_t set_special(req *q)
{
    if (!(rd32(q, 0) & (uint32_t)BITS_COMPLEX) || q->ndesc != 1 || q->len != 52)
        return fail(q, MIG_BAD_ARGUMENTS);
    if (q->b[39] != DESC_PORT)
        return fail(q, MIG_TYPE_ERROR);
    int32_t which = (int32_t)rd32(q, 48);
    if (which == 1 || which == 2 || which == 9)
        return fail(q, KERN_NO_ACCESS);
    if (which != 4 && which != 10)
        return fail(q, KERN_INVALID_ARGUMENT);
    swap_right(&T.special[which], q->r[0]);
    q->nr = 0;
    return simple(q, 0);
}

/**
 * @brief thread_create (3411): a new thread of the task that has not run, as the Mac makes one for an ordinary
 * process; its port comes back in a port descriptor.
 */
/// coverage: macos/mig 3411
static uint32_t thread_create(req *q)
{
    mac_right r = mac_thread_create();
    if (!r.port)
        return simple(q, KERN_RESOURCE_SHORTAGE);
    return port_reply(q, r);
}

/**
 * @brief thread_create_running (3412; flavor at 32, count at 36, the state after): a state the flavor does not fill is
 * KERN_INVALID_ARGUMENT as on the Mac (for an x86_64 process Rosetta returns it from mach_msg itself). Starting a new thread at a given state needs the layer's own thread creation,
 * which it does not have yet: KERN_FAILURE, named.
 */
#if defined(RL_MAC_X64)
static _Thread_local uint32_t *mr_out;
#endif

/// coverage: macos/mig 3412
static uint32_t thread_create_running(req *q)
{
    uint32_t cnt = rd32(q, 36);
    if (q->len < 40 || q->len - 40 != 4 * cnt)
        return fail(q, MIG_BAD_ARGUMENTS);
    if (cnt == 0 || !mac_state_flavor_valid((int32_t)rd32(q, BODY))) {
#if defined(RL_MAC_X64)
        *mr_out = KERN_INVALID_ARGUMENT;
        return 0;
#else
        return simple(q, KERN_INVALID_ARGUMENT);
#endif
    }
    rl_report_unknown(0x5448524352000000ull, "macos", "thread_create_running is not answered (KERN_FAILURE)");
    return simple(q, KERN_FAILURE);
}

/// coverage: macos/mig 3413
static uint32_t set_exc(req *q) { return mac_exc_set(q, &T.exc, false); }

/// coverage: macos/mig 3414
static uint32_t get_exc(req *q) { return mac_exc_get(q, &T.exc, false); }

/// coverage: macos/mig 3415
static uint32_t swap_exc(req *q) { return mac_exc_set(q, &T.exc, true); }

/// coverage: macos/mig 3460
static uint32_t get_exc_info(req *q) { return mac_exc_get(q, &T.exc, true); }

/**
 * @brief semaphore_create (3418; policy at 32, value at 36): a semaphore port in a port descriptor, as the Mac's
 * libsystem_kernel stub numbers it (task.defs' conditional routines move the numbering).
 */
/// coverage: macos/mig 3418
static uint32_t sem_create(req *q)
{
    uint32_t sem = mac_sem_create((int32_t)rd32(q, 36));
    if (!sem)
        return simple(q, KERN_RESOURCE_SHORTAGE);
    head(q, 40, true);
    uint32_t w[4] = { 1, mac_ipc_copyout_kernel_send(sem), 0, (uint32_t)MAC_MSGT_MOVE_SEND << 16 };
    mac_ipc_deallocate(sem);
    memcpy(q->b + HDR, w, sizeof w);
    return 40;
}

/// coverage: macos/mig 3419
static uint32_t sem_destroy(req *q)
{
    if (!(rd32(q, 0) & (uint32_t)BITS_COMPLEX) || q->ndesc != 1 || q->len != 40)
        return fail(q, MIG_BAD_ARGUMENTS);
    if (q->b[39] != DESC_PORT)
        return fail(q, MIG_TYPE_ERROR);
    return fail(q, KERN_INVALID_ARGUMENT);
}

/**
 * @brief semaphore_destroy (3419) as the kernel takes it: a semaphore's send right moved in its descriptor destroys
 * the semaphore (waking its waiters); anything else is carried in and dropped with KERN_INVALID_ARGUMENT.
 */
static bool sem_destroy_direct(uint8_t *buf, uint32_t len)
{
    uint32_t bits = 0, n = 0, name = 0;
    memcpy(&bits, buf, 4);
    memcpy(&n, buf + HDR, 4);
    memcpy(&name, buf + 28, 4);
    if (!(bits & (uint32_t)BITS_COMPLEX) || n != 1 || len != 40 || buf[39] != DESC_PORT || buf[38] != MAC_MSGT_MOVE_SEND)
        return false;
    return mac_ipc_kobject(name, NULL) == MAC_KO_SEMAPHORE && mac_sem_destroy(name) == 0;
}

static bool role_ok(int32_t role) { return role == 1 || role == 2 || role == 7; }

static bool qos_ok(uint32_t v) { return v == 0 || ((v >> 16) == 0xff && (v & 0xffff) >= 1 && (v & 0xffff) <= 6); }

/**
 * @brief task_policy_set (3420; flavor at 32, count at 36, words after): the role (TASK_CATEGORY_POLICY) a process may
 * give itself (foreground, background, default application) and the QoS tiers; every other flavor
 * KERN_INVALID_ARGUMENT as for an unprivileged process.
 */
/// coverage: macos/mig 3420
static uint32_t policy_set(req *q)
{
    uint32_t cnt = rd32(q, 36);
    if (cnt > POLICY_MAX || q->len != 40 + 4 * cnt)
        return fail(q, MIG_BAD_ARGUMENTS);
    int32_t flavor = (int32_t)rd32(q, BODY);
    uint32_t a = cnt ? rd32(q, 40) : 0, b = cnt > 1 ? rd32(q, 44) : 0;
    if (flavor == 1) {
        if (cnt < 1 || !role_ok((int32_t)a))
            return simple(q, KERN_INVALID_ARGUMENT);
        T.role = (int32_t)a;
        return simple(q, 0);
    }
    if (flavor == 8 || flavor == 9) {
        if (cnt < 2 || !qos_ok(a) || !qos_ok(b))
            return simple(q, KERN_INVALID_ARGUMENT);
        uint32_t *t = flavor == 8 ? T.base_qos : T.qos;
        t[0] = a;
        t[1] = b;
        return simple(q, 0);
    }
    return simple(q, KERN_INVALID_ARGUMENT);
}

/**
 * @brief task_policy_get (3421; flavor at 32, count at 36, get_default at 40): the role, suppression and QoS flavors
 * the Mac answers; the reply carries the count asked for (xnu leaves it as it was) and get_default after the words.
 */
/// coverage: macos/mig 3421
static uint32_t policy_get(req *q)
{
    int32_t flavor = (int32_t)rd32(q, BODY);
    uint32_t cnt = rd32(q, 36), def = rd32(q, 40);
    if (cnt > POLICY_MAX)
        cnt = POLICY_MAX;
    uint32_t w[POLICY_MAX];
    memset(w, 0, sizeof w);
    uint32_t need = 0;
    switch (flavor) {
    case 1:
        need = 1;
        w[0] = def ? 0 : (uint32_t)T.role;
        break;
    case 3:
        need = 7;
        break;
    case 8:
    case 9:
        need = 2;
        if (!def) {
            const uint32_t *t = flavor == 8 ? T.base_qos : T.qos;
            w[0] = t[0];
            w[1] = t[1];
        }
        break;
    case 4:
        return simple(q, KERN_PROTECTION_FAILURE);
    default:
        return simple(q, KERN_INVALID_ARGUMENT);
    }
    if (cnt < need)
        return simple(q, KERN_INVALID_ARGUMENT);
    uint32_t size = array_reply(q, w, cnt);
    wr32(q, size, def);
    head(q, size + 4, false);
    return size + 4;
}

/// coverage: macos/mig 3401
static uint32_t task_terminate(req *q) { return simple(q, KERN_FAILURE); }

/** @brief task_set_info (3406): no flavor is settable by an unprivileged process. */
/// coverage: macos/mig 3406
static uint32_t set_info(req *q) { return simple(q, KERN_INVALID_ARGUMENT); }

/** @brief task_get_state and task_set_state (3433, 3434): no task-wide state on arm64 or x86-64. */
/// coverage: macos/mig 3433 3434
static uint32_t task_state(req *q) { return simple(q, KERN_INVALID_ARGUMENT); }

/// coverage: macos/mig 3435
static uint32_t footprint_limit(req *q) { return simple(q, KERN_NO_ACCESS); }

/** @brief task_resume2 (3437): the token a suspend2 hands out is the only port it acts on; the task port is not. */
/// coverage: macos/mig 3437
static uint32_t resume2(req *q) { return simple(q, KERN_INVALID_ARGUMENT); }

/** @brief task_purgable_info (3438): no purgeable memory, a zeroed vm_purgeable_info. */
/// coverage: macos/mig 3438
static uint32_t purgable_info(req *q)
{
    uint32_t w[68];
    memset(w, 0, sizeof w);
    return ret_words(q, 0, w, 68);
}

/** @brief task_get_mach_voucher (3439): the task has no voucher, a null port. */
/// coverage: macos/mig 3439
static uint32_t get_voucher(req *q) { return port_reply(q, (mac_right){ 0, 0 }); }

/// coverage: macos/mig 3440
static uint32_t set_voucher(req *q) { return fail(q, 0); }

/** @brief The routines the Mac answers an ordinary process with one return code, whatever the request. */
/// coverage: macos/mig 3441 3446 3448 3449 3461 3462 3463
static uint32_t not_supported(req *q) { return fail(q, KERN_NOT_SUPPORTED); }

/// coverage: macos/mig 3443 3450 3464
static uint32_t invalid(req *q) { return fail(q, KERN_INVALID_ARGUMENT); }

/** @brief Routines the Mac's kernel no longer has: MIG_BAD_ID. */
static uint32_t gone(req *q) { return fail(q, MIG_BAD_ID); }

/**
 * @brief task_register_dyld_image_infos and task_unregister_dyld_image_infos (3444, 3445): an out-of-line array of
 * 40-byte dyld_kernel_image_info records whose size must match the count (MIG_TYPE_ERROR), none at all
 * KERN_INVALID_ADDRESS. The Mac keeps them only for task_get_dyld_image_infos, which it does not answer.
 */
/// coverage: macos/mig 3444 3445
static uint32_t dyld_images(req *q)
{
    if (!(rd32(q, 0) & (uint32_t)BITS_COMPLEX) || q->ndesc != 1 || q->len != 56)
        return fail(q, MIG_BAD_ARGUMENTS);
    if (q->b[39] != DESC_OOL)
        return fail(q, MIG_TYPE_ERROR);
    uint32_t size = rd32(q, 40), cnt = rd32(q, 52);
    if (size != cnt * DYLD_IMAGE_INFO)
        return fail(q, MIG_TYPE_ERROR);
    return simple(q, cnt ? 0 : KERN_INVALID_ADDRESS);
}

/// coverage: macos/mig 3447
static uint32_t dyld_shared_cache(req *q) { return simple(q, 0); }

/**
 * @brief task_inspect (3451): TASK_INSPECT_BASIC_COUNTS (instructions and cycles retired); relift counts neither, so
 * both are 0.
 */
/// coverage: macos/mig 3451
static uint32_t inspect(req *q)
{
    uint32_t w[4] = { 0, 0, 0, 0 };
    if (rd32(q, BODY) != 1 || rd32(q, 36) < 4)
        return simple(q, KERN_INVALID_ARGUMENT);
    return array_reply(q, w, 4);
}

/// coverage: macos/mig 3452
static uint32_t get_guard_behavior(req *q) { return ret_words(q, 0, &T.guard_behavior, 1); }

/// coverage: macos/mig 3453
static uint32_t set_guard_behavior(req *q)
{
    T.guard_behavior = rd32(q, BODY);
    return simple(q, 0);
}

/// coverage: macos/mig 3455
static uint32_t is_self(req *q)
{
    uint32_t one = 1;
    return ret_words(q, 0, &one, 1);
}

static void notify_magic(void);

/**
 * @brief task_dyld_process_info_notify_register (3456): a send right kept (at most 8) for dyld's image notifications;
 * a null port is KERN_INVALID_RIGHT. Nothing sends to them yet: the layer has no remote dyld inspection.
 */
/// coverage: macos/mig 3456
static uint32_t notify_register(req *q)
{
    if (!(rd32(q, 0) & (uint32_t)BITS_COMPLEX) || q->ndesc != 1 || q->len != 40)
        return fail(q, MIG_BAD_ARGUMENTS);
    if (q->b[39] != DESC_PORT)
        return fail(q, MIG_TYPE_ERROR);
    if (!q->r[0].port || q->r[0].port == 0xffffffffu)
        return fail(q, KERN_INVALID_RIGHT);
    for (uint32_t i = 0; i < NOTIFY_MAX; i++)
        if (!T.notify[i].port) {
            T.notify[i] = q->r[0];
            q->nr = 0;
            notify_magic();
            return simple(q, 0);
        }
    return fail(q, KERN_RESOURCE_SHORTAGE);
}

/** @brief The notify field of dyld_all_image_infos (notifyPorts, at 200 in the 64-bit layout) gets the Mac's magic
 * while a port is registered and 0 otherwise, as task_dyld_process_info_update_helper writes it. */
static void notify_magic(void)
{
    uint64_t at = mac_dyld_images();
    uint32_t v = 0;
    for (uint32_t i = 0; i < NOTIFY_MAX; i++)
        if (T.notify[i].port)
            v = 0x49414e46u;
    if (at)
        mac_copyout(at + 200, &v, 4);
}

uint32_t mac_task_dyld_notify(mac_right *out, uint32_t max)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < NOTIFY_MAX; i++) {
        if (!T.notify[i].port)
            continue;
        if (!mac_ipc_right_live(T.notify[i])) {
            mac_ipc_right_drop(T.notify[i]);
            T.notify[i] = (mac_right){ 0, 0 };
            continue;
        }
        if (n < max)
            out[n] = mac_ipc_right_copy(T.notify[i]);
        n++;
    }
    notify_magic();
    return n;
}

/** @brief task_dyld_process_info_notify_deregister (3459; a name at 32): the registered right to that port goes. */
/// coverage: macos/mig 3459
static uint32_t notify_deregister(req *q)
{
    mac_right r = copy_name(rd32(q, BODY));
    for (uint32_t i = 0; i < NOTIFY_MAX && r.port; i++)
        if (T.notify[i].port == r.port) {
            mac_ipc_right_drop(T.notify[i]);
            T.notify[i] = (mac_right){ 0, 0 };
            break;
        }
    mac_ipc_right_drop(r);
    notify_magic();
    return simple(q, 0);
}

/** @brief task_create_identity_token (3457): a token port, which task_identity_token_get_task_port answers. */
/// coverage: macos/mig 3457
static uint32_t identity_token(req *q) { return port_reply(q, kernel_right(MAC_KO_OPAQUE, OPAQUE_TOKEN)); }

/**
 * @brief task_identity_token_get_task_port (3458, sent to a token; flavor at 32): the task's control, read, inspect or
 * name port for flavors 0 to 3, as the Mac hands its own process's ports back.
 */
/// coverage: macos/mig 3458
static uint32_t token_task_port(req *q)
{
    static const uint8_t slot[4] = { 0, 6, 5, 3 };
    uint32_t flavor = rd32(q, BODY);
    if (flavor > 3)
        return simple(q, KERN_INVALID_ARGUMENT);
    mac_right r = flavor ? mac_ipc_right_copy(T.special[slot[flavor]]) : copy_name(MAC_NAME_TASK);
    return port_reply(q, r);
}

/**
 * @brief task_register_hardened_exception_handler (3465): the Mac takes a null handler with KERN_SUCCESS; a hardened
 * handler is answered the same but not kept, so exceptions reach only the ports set with 3413 and 3613 (mach_exc.c).
 */
/// coverage: macos/mig 3465
static uint32_t hardened_handler(req *q) { return fail(q, 0); }

/** @brief task_generate_corpse (3442): relift cannot build a corpse (a kcdata image of the task). */
/// coverage: macos/mig 3442
static uint32_t corpse(req *q)
{
    rl_report_unknown(0x434f525053450000ull, "macos", "task_generate_corpse is not answered (KERN_RESOURCE_SHORTAGE)");
    return simple(q, KERN_RESOURCE_SHORTAGE);
}

typedef uint32_t handler(req *q);

/** @brief A routine: its handler and the exact request size of a simple request (0: the handler checks). */
typedef struct route {
    handler *fn;
    uint16_t size;
} route;

static const route g_routes[66] = {
    [0] = { gone, 0 },           [1] = { task_terminate, 24 },  [2] = { task_threads, 24 },
    [3] = { ports_register, 0 }, [4] = { ports_lookup, 24 },    [5] = { task_info, 40 },
    [6] = { set_info, 0 },       [7] = { task_suspend, 24 },    [8] = { task_resume, 24 },
    [9] = { get_special, 36 },   [10] = { set_special, 0 },     [11] = { thread_create, 24 },
    [12] = { thread_create_running, 0 }, [13] = { set_exc, 0 }, [14] = { get_exc, 36 },
    [15] = { swap_exc, 0 },      [16] = { gone, 0 },            [17] = { gone, 0 },
    [18] = { sem_create, 40 },   [19] = { sem_destroy, 0 },     [20] = { policy_set, 0 },
    [21] = { policy_get, 44 },   [22] = { gone, 0 },            [23] = { gone, 0 },
    [24] = { gone, 0 },          [25] = { gone, 0 },            [26] = { gone, 0 },
    [27] = { gone, 0 },          [28] = { gone, 0 },            [29] = { gone, 0 },
    [30] = { gone, 0 },          [31] = { gone, 0 },            [32] = { gone, 0 },
    [33] = { task_state, 0 },    [34] = { task_state, 0 },      [35] = { footprint_limit, 36 },
    [36] = { task_suspend, 24 }, [37] = { resume2, 24 },        [38] = { purgable_info, 24 },
    [39] = { get_voucher, 36 },  [40] = { set_voucher, 0 },     [41] = { not_supported, 0 },
    [42] = { corpse, 24 },       [43] = { invalid, 0 },         [44] = { dyld_images, 0 },
    [45] = { dyld_images, 0 },   [46] = { not_supported, 0 },   [47] = { dyld_shared_cache, 80 },
    [48] = { not_supported, 0 }, [49] = { not_supported, 0 },   [50] = { invalid, 0 },
    [51] = { inspect, 40 },      [52] = { get_guard_behavior, 24 }, [53] = { set_guard_behavior, 36 },
    [54] = { gone, 0 },          [55] = { is_self, 24 },        [56] = { notify_register, 0 },
    [57] = { identity_token, 24 }, [58] = { token_task_port, 36 }, [59] = { notify_deregister, 36 },
    [60] = { get_exc_info, 36 }, [61] = { not_supported, 0 },   [62] = { not_supported, 0 },
    [63] = { not_supported, 0 }, [64] = { invalid, 0 },         [65] = { hardened_handler, 0 },
};

uint32_t mac_mig_task(uint8_t *buf, uint32_t len, uint32_t local, int32_t id, uint32_t rcv, mac_ko ko, uint64_t kid,
                      uint32_t *mr)
{
    *mr = 0;
    task_ready();
    req q;
    bool token = ko == MAC_KO_OPAQUE && kid == OPAQUE_TOKEN;
    bool reader = ko == MAC_KO_OPAQUE && (kid == OPAQUE_NAME || kid == OPAQUE_INSPECT || kid == OPAQUE_READ);
    if ((ko != MAC_KO_TASK || id == 3458) && !(token && id == 3458) && !(reader && id == 3405)) {
        *mr = req_begin(&q, buf, len, local, id, rcv);
        return *mr ? 0 : fail(&q, token ? MIG_BAD_ID : KERN_INVALID_ARGUMENT);
    }
    if (id == 3419 && sem_destroy_direct(buf, len)) {
        memset(&q, 0, sizeof q);
        q.b = buf;
        q.local = local;
        q.id = id;
        return simple(&q, 0);
    }
    *mr = req_begin(&q, buf, len, local, id, rcv);
    if (*mr)
        return 0;
    const route *r = &g_routes[id - 3400];
    if (r->size && !simple_ok(&q, r->size))
        return fail(&q, MIG_BAD_ARGUMENTS);
#if defined(RL_MAC_X64)
    mr_out = mr;
#endif
    return r->fn(&q);
}

static bool same(const mac_exc *x, int i, int j)
{
    return x->port[i].port == x->port[j].port && x->behavior[i] == x->behavior[j] && x->flavor[i] == x->flavor[j];
}

/** @brief Groups the actions of mask as task_get_exception_ports does: each new port, behavior and flavor starts a
 * group in exception order, later types join the group they match. The group's first type indexes its action. */
static uint32_t groups(const mac_exc *x, uint32_t mask, uint32_t masks[EXC_TYPES], int first[EXC_TYPES])
{
    uint32_t n = 0;
    for (int i = 1; i < EXC_TYPES; i++) {
        if (!(mask & (1u << i)))
            continue;
        uint32_t j = 0;
        while (j < n && !same(x, first[j], i))
            j++;
        if (j == n) {
            first[n] = i;
            masks[n++] = 0;
        }
        masks[j] |= 1u << i;
    }
    return n;
}

/** @brief The get/swap reply: 32 port descriptors, NDR, the count, the masks, behaviors and flavors. */
static uint32_t exc_reply(req *q, const mac_exc *x, uint32_t mask)
{
    uint32_t masks[EXC_TYPES];
    int first[EXC_TYPES];
    uint32_t n = x->used ? groups(x, mask, masks, first) : 0;
    uint32_t size = 424 + 12 * n;
    bool fit = fits(q, size);
    uint32_t names[EXC_TYPES];
    int32_t beh[EXC_TYPES], fl[EXC_TYPES];
    for (uint32_t j = 0; j < n; j++) {
        mac_right r = mac_ipc_right_copy(x->port[first[j]]);
        names[j] = 0;
        if (fit)
            names[j] = mac_ipc_copyout(r);
        else
            mac_ipc_right_drop(r);
        beh[j] = x->behavior[first[j]];
        fl[j] = x->flavor[first[j]];
    }
    head(q, size, true);
    wr32(q, HDR, 32);
    for (uint32_t j = 0; j < 32; j++) {
        uint32_t d[3] = { j < n ? names[j] : 0, 0, (uint32_t)MAC_MSGT_MOVE_SEND << 16 };
        memcpy(q->b + 28 + 12 * j, d, sizeof d);
    }
    put_ndr(q->b + 412);
    wr32(q, 420, n);
    for (uint32_t j = 0; j < n; j++) {
        wr32(q, 424 + 4 * j, masks[j]);
        wr32(q, 424 + 4 * n + 4 * j, (uint32_t)beh[j]);
        wr32(q, 424 + 8 * n + 4 * j, (uint32_t)fl[j]);
    }
    return size;
}

bool mac_state_flavor_valid(int32_t f)
{
#if defined(RL_MAC_X64)
    return (f >= 1 && f <= 12) || (f >= 16 && f <= 25);
#else
    return (f >= 1 && f <= 7) || f == 9 || f == 14 || f == 15 || f == 16 || f == 17 || f == 19 || f == 27;
#endif
}

bool mac_task_exc_action(int type, mac_right *port, int32_t *behavior, int32_t *flavor)
{
    task_ready();
    mac_right p = { 0, 0 };
    if (T.exc.used && type > 0 && type < EXC_TYPES) {
        p = T.exc.port[type];
        *behavior = T.exc.behavior[type];
        *flavor = T.exc.flavor[type];
    }
    *port = p.port ? mac_ipc_right_copy(p) : p;
    return port->port != 0;
}

mac_right mac_task_id_token(void) { return kernel_right(MAC_KO_OPAQUE, OPAQUE_TOKEN); }

/** @brief set_exception_ports_validation: the mask, the behavior (for a real port), the flavor, and the protected
 * and backtrace behaviors that need MACH_EXCEPTION_CODES. */
static int32_t exc_validate(uint32_t mask, bool port, int32_t behavior, int32_t flavor)
{
    if (mask & ~(uint32_t)EXC_MASK_VALID)
        return KERN_INVALID_ARGUMENT;
    int32_t kind = behavior & ~(BEHAVIOR_CODES | BEHAVIOR_BACKTRACE);
    if (port && (kind < 1 || kind > 5))
        return KERN_INVALID_ARGUMENT;
    if (flavor != 0 && !mac_state_flavor_valid(flavor))
        return KERN_INVALID_ARGUMENT;
    if ((kind == 4 || (behavior & BEHAVIOR_BACKTRACE)) && !(behavior & BEHAVIOR_CODES))
        return KERN_INVALID_ARGUMENT;
#if defined(RL_MAC_X64)
    if (port && kind >= 4)
        return KERN_INVALID_ARGUMENT;
#endif
    return 0;
}

uint32_t mac_exc_set(req *q, mac_exc *x, bool swap)
{
    if (!(rd32(q, 0) & (uint32_t)BITS_COMPLEX) || q->ndesc != 1 || q->len != 60)
        return fail(q, MIG_BAD_ARGUMENTS);
    if (q->b[39] != DESC_PORT)
        return fail(q, MIG_TYPE_ERROR);
    uint32_t mask = rd32(q, 48);
    int32_t behavior = (int32_t)rd32(q, 52), flavor = (int32_t)rd32(q, 56);
    mac_right port = q->r[0];
    bool real = port.port && port.port != 0xffffffffu;
    int32_t kr = exc_validate(mask, real, behavior, flavor);
    if (kr)
        return fail(q, kr);
    q->nr = 0;
    mac_exc old = *x;
    uint32_t size = 0;
    if (swap) {
        for (int i = 0; i < EXC_TYPES; i++)
            old.port[i] = mac_ipc_right_copy(x->port[i]);
    }
    x->used = true;
    for (int i = 1; i < EXC_TYPES; i++) {
        if (!(mask & (1u << i)))
            continue;
        swap_right(&x->port[i], mac_ipc_right_copy(port));
        x->behavior[i] = behavior;
        x->flavor[i] = flavor;
    }
    mac_ipc_right_drop(port);
    if (swap) {
        size = exc_reply(q, &old, mask);
        for (int i = 0; i < EXC_TYPES; i++)
            mac_ipc_right_drop(old.port[i]);
        return size;
    }
    return simple(q, 0);
}

uint32_t mac_exc_get(req *q, mac_exc *x, bool info)
{
    uint32_t mask = rd32(q, BODY);
    if (mask & ~(uint32_t)EXC_MASK_VALID)
        return simple(q, KERN_INVALID_ARGUMENT);
    if (!info)
        return exc_reply(q, x, mask);
    uint32_t masks[EXC_TYPES];
    int first[EXC_TYPES];
    uint32_t n = x->used ? groups(x, mask, masks, first) : 0;
    head(q, 40 + 20 * n, false);
    put_ndr(q->b + HDR);
    wr32(q, BODY, 0);
    wr32(q, 36, n);
    for (uint32_t j = 0; j < n; j++) {
        wr32(q, 40 + 4 * j, masks[j]);
        wr64(q, 40 + 4 * n + 8 * j, mac_ipc_right_tag(x->port[first[j]]));
        wr32(q, 40 + 12 * n + 4 * j, (uint32_t)x->behavior[first[j]]);
        wr32(q, 40 + 16 * n + 4 * j, (uint32_t)x->flavor[first[j]]);
    }
    return 40 + 20 * n;
}

void mac_exc_clear(mac_exc *x)
{
    for (int i = 0; i < EXC_TYPES; i++)
        mac_ipc_right_drop(x->port[i]);
    memset(x, 0, sizeof *x);
}

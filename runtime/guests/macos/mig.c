/**
 * @file mig.c
 * @brief Mach messages to the kernel's own ports (the task, thread and host ports): mach_msg2_trap with a send and a
 * receive, as libSystem's MIG stubs make it. The request is read from the guest buffer and the reply written back
 * into it in the layout the Mac's kernel delivers (runtime/tools/macos/migcap.c on Mac14,3, macOS 26.4.1): bits
 * 0x1200, no remote port, the reply port as the local port, id request + 100, the NDR record and the return code,
 * then a format-0 trailer of 8 bytes. host_get_clock_service hands out a system and a calendar clock port, which answer
 * clock_get_time and clock_get_attributes; task routine 3418 is semaphore_create on this macOS (libsystem_kernel's own
 * stub sends that id; task.defs' conditional routines move the numbering) and hands out a semaphore port the
 * semaphore traps act on. A routine the layer does not answer gets the kernel's own MIG_BAD_ID reply
 * and is reported by name, so the next stop names itself.
 */
#include "mac_priv.h"
#include "mach_ipc.h"
#include "mhost.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

enum {
    MSGH_HDR = 24,
    MIG_BAD_ID = -303,
    MACH_SEND_INVALID_MEMORY = 0x1000000c,
    MACH_RCV_INVALID_DATA = 0x10004008,
    MACH_RCV_TOO_LARGE = 0x10004004,
    MACH_SEND_INVALID_DEST = 0x10000003,
    /* coverage: macos/mig 200 */
    HOST_INFO = 200,
    /* coverage: macos/mig 206 */
    HOST_GET_CLOCK_SERVICE = 206,
    HOST_BASIC_INFO = 1,
    HOST_PRIORITY_INFO = 5,
    /* coverage: macos/mig 3418 */
    SEMAPHORE_CREATE = 3418,
    MACH_VM_MAP = 4811,
    RECLAIM_ALLOCATE = 4822,
    RESTARTABLE_REGISTER = 8000,
    RESTARTABLE_SYNCHRONIZE = 8001,
    KERN_FAILURE = 5,
    KERN_NOT_SUPPORTED = 46,
    KERN_RESOURCE_SHORTAGE = 6,
    RR_RANGES_MAX = 64,
    RR_OFFSET_MAX = 4096,
    RECLAIM_HEADER = 112,
    RECLAIM_ENTRY = 16,
    KERN_NO_SPACE = 3,
    SEMAPHORE_DESTROY = 3419,
    CLOCK_GET_TIME = 1000,
    /* coverage: macos/mig 1001 */
    CLOCK_GET_ATTRIBUTES = 1001,
    CLOCK_GET_TIME_RES = 1,
    KERN_INVALID_ARGUMENT = 4,
    TASK_GET_SPECIAL_PORT = 3409,
    /* coverage: macos/mig 3410 */
    TASK_SET_SPECIAL_PORT = 3410,
    TASK_INFO = 3405,
    TASK_AUDIT_TOKEN = 15,
    KERN_INVALID_CAPABILITY = 0x35,
};

/** @brief A clock's CLOCK_GET_TIME_RES on the Mac, in nanoseconds (migcap.c: both clocks). */
#define MAC_CLOCK_RES_NS 10000000

/** @brief NDR_record as the Mac's kernel writes it (migcap.c). */
static const uint8_t g_ndr[8] = { 0, 0, 0, 0, 1, 0, 0, 0 };

/** @brief host_info(HOST_PRIORITY_INFO) on the Mac: kernel, system, server, user, depress, idle, minimum, maximum. */
static const int32_t g_host_priority[8] = { 0x50, 0x50, 0x40, 0x1f, 0, 0, 0, 0x4f };

/**
 * @brief host_info(HOST_BASIC_INFO) on the Mac (runtime/tools/macos/hostbasic.c on Mac14,3, macOS 26.4.1): max and
 * available CPUs, memory_size (32-bit), cpu_type, cpu_subtype, cpu_threadtype, physical and logical CPUs and their
 * maxima, max_mem (64-bit). An x86_64 process is told an x86-64 CPU (CPU_TYPE_X86_64, CPU_SUBTYPE_X86_ARCH1),
 * an arm64 one the M2 (CPU_TYPE_ARM64, CPU_SUBTYPE_ARM64E).
 */
static const int32_t g_host_basic[12] = {
    8, 8, (int32_t)0xe0c54000u,
#if defined(RL_MAC_X64)
    0x00000007, 4,
#else
    0x0100000c, 2,
#endif
    0, 8, 8, 8, 8, 0, 2,
};

/** @brief Writes the reply header, NDR and return code for request id at buf; the reply body follows at 40. */
static void reply_head(uint8_t *buf, uint32_t size, uint32_t local, int32_t id, int32_t ret)
{
    uint32_t h[6] = { 0x1200, size, 0, local, 0, (uint32_t)(id + 100) };
    memcpy(buf, h, sizeof h);
    memcpy(buf + MSGH_HDR, g_ndr, sizeof g_ndr);
    memcpy(buf + MSGH_HDR + 8, &ret, 4);
}

static void trailer(uint8_t *buf, uint32_t size)
{
    uint32_t t[2] = { 0, 8 };
    memcpy(buf + size, t, sizeof t);
}

static const char *port_name(mac_ko ko)
{
    switch (ko) {
    case MAC_KO_TASK: return "task";
    case MAC_KO_THREAD: return "thread";
    case MAC_KO_HOST: return "host";
    case MAC_KO_CLOCK: return "clock";
    case MAC_KO_SEMAPHORE: return "semaphore";
    case MAC_KO_BOOTSTRAP: return "bootstrap";
    default: return "kernel";
    }
}

/**
 * @brief A reply moving one send right to port (host_get_clock_service's and semaphore_create's on the Mac: a complex
 * message with one port descriptor, disposition 0x11, no NDR or return code). The right is the receiver's now: a new
 * user reference under the name the space already has for the port (mach_space.c).
 */
static uint32_t send_right_reply(uint8_t *buf, uint32_t local, int32_t id, uint32_t name)
{
    uint32_t r[10] = { 0x80001200, 40, 0, local, 0, (uint32_t)(id + 100), 1, name, 0, 0x00110000 };
    memcpy(buf, r, sizeof r);
    return 40;
}

static uint32_t clock_service(uint8_t *buf, uint32_t local, int32_t id, uint32_t name)
{
    return send_right_reply(buf, local, id, mac_ipc_copyout_kernel_send(name));
}

/** @brief clock_get_time: the system clock counts from boot (the host's monotonic clock), the calendar clock is the
 * wall clock; a mach_timespec of 32-bit seconds and nanoseconds. */
/* coverage: macos/mig 1000 */
static uint32_t clock_time(uint8_t *buf, uint64_t clock, uint32_t local, int32_t id)
{
    struct timespec ts;
    clock_gettime(clock == 0 ? CLOCK_MONOTONIC : CLOCK_REALTIME, &ts);
    uint32_t t[2] = { (uint32_t)ts.tv_sec, (uint32_t)ts.tv_nsec };
    reply_head(buf, 44, local, id, 0);
    memcpy(buf + 36, t, sizeof t);
    return 44;
}

/**
 * @brief mach_vm_map on the task port (routine 4811) with no memory object: anonymous memory as the trap form maps it.
 * The request (100 bytes): one port descriptor (the object) at 28, then the address at 48, size 56, mask 64, flags 72,
 * offset 76, copy 84, protections 88 and 92, inheritance 96. The reply as the Mac sends it (migcap.c): 44 bytes, NDR,
 * the return code and the address at 36. A request with a memory object is not answered (MIG_BAD_ID) and is named.
 */
/* coverage: macos/mig 4811 */
static uint32_t vm_map(uint8_t *buf, uint32_t local, int32_t id)
{
    uint32_t object = 0;
    uint64_t at = 0, size = 0, mask = 0;
    int32_t flags = 0, cur = 0;
    memcpy(&object, buf + 28, 4);
    memcpy(&at, buf + 48, 8);
    memcpy(&size, buf + 56, 8);
    memcpy(&mask, buf + 64, 8);
    memcpy(&flags, buf + 72, 4);
    memcpy(&cur, buf + 88, 4);
    if (object != 0) {
        rl_report_unknown(0x564d4d4150000000ull ^ object, "macos", "mach_vm_map of memory object 0x%x is not answered (MIG_BAD_ID)",
                          object);
        reply_head(buf, 36, local, id, MIG_BAD_ID);
        return 36;
    }
    uint64_t got = mac_map_anon(at, size, mask, flags & 1, (uint32_t)cur);
    reply_head(buf, 44, local, id, got ? 0 : KERN_NO_SPACE);
    memcpy(buf + 36, &got, 8);
    return 44;
}

/** @brief VM_RECLAIM_RESOURCE_SHORTAGE (err_vm | err_sub(1) | 6): the task already has a ring. */
#define VM_RECLAIM_RESOURCE_SHORTAGE 0x20004006

/** @brief The restartable ranges the task registered (osfmk/kern/restartable.c), sorted by location. */
typedef struct mac_rr {
    uint64_t location;
    uint16_t length;
    uint16_t recovery_offs;
    uint32_t flags;
} mac_rr;

static mac_rr g_rr[RR_RANGES_MAX];
static uint32_t g_rr_count;
static uint64_t g_reclaim_ring;

static int rr_cmp(const void *a, const void *b)
{
    uint64_t x = ((const mac_rr *)a)->location, y = ((const mac_rr *)b)->location;
    return x < y ? -1 : x > y;
}

/**
 * @brief task_restartable_ranges_register (task routine 8000) as xnu's release kernel answers it: the ranges (inline:
 * count at 32, 16-byte ranges from 36) are validated as _ranges_validate does, registered once (a second call, or a
 * call with more than one thread, is KERN_NOT_SUPPORTED), at most 64. The layer has one guest thread and delivers no
 * asynchronous signal, so a lifted thread is never interrupted inside a range and no restart is owed yet; the ranges
 * are kept for the layer that will.
 */
/**
 * @brief task_restartable_ranges_synchronize (task routine 8001): xnu resets every other thread of the task that is
 * inside a registered range to its recovery point, then returns KERN_SUCCESS (restartable.c). The layer runs one guest
 * thread and interrupts none, so there is nothing to reset: KERN_SUCCESS, the same gap as the ranges (GAPS.md).
 */
/* coverage: macos/mig 8001 */
static int32_t restartable_synchronize(void) { return 0; }

/* coverage: macos/mig 8000 */
static int32_t restartable_register(const uint8_t *buf)
{
    uint32_t n = 0;
    memcpy(&n, buf + 32, 4);
    if (n == 0 || n > RR_RANGES_MAX)
        return n == 0 ? KERN_INVALID_ARGUMENT : KERN_RESOURCE_SHORTAGE;
    mac_rr r[RR_RANGES_MAX];
    memcpy(r, buf + 36, n * sizeof *r);
    qsort(r, n, sizeof *r, rr_cmp);
    for (uint32_t i = 0; i < n; i++) {
        uint64_t end = r[i].location + r[i].length;
        if (r[i].length > RR_OFFSET_MAX || r[i].recovery_offs > RR_OFFSET_MAX || r[i].flags || end < r[i].location ||
            (i + 1 < n && end > r[i + 1].location))
            return KERN_INVALID_ARGUMENT;
    }
    if (g_rr_count)
        return KERN_NOT_SUPPORTED;
    memcpy(g_rr, r, n * sizeof *r);
    g_rr_count = n;
    return 0;
}

uint32_t mac_rr_get(uint64_t *location, uint16_t *length, uint16_t *recovery, uint32_t max)
{
    uint32_t n = g_rr_count < max ? g_rr_count : max;
    for (uint32_t i = 0; i < n; i++) {
        location[i] = g_rr[i].location;
        length[i] = g_rr[i].length;
        recovery[i] = g_rr[i].recovery_offs;
    }
    return g_rr_count;
}

int32_t mac_rr_register_at(uint64_t buf)
{
    uint8_t msg[36 + RR_RANGES_MAX * sizeof(mac_rr)];
    if (!mac_copyin(msg, buf, 36))
        return KERN_INVALID_ARGUMENT;
    uint32_t n;
    memcpy(&n, msg + 32, sizeof n);
    if (n <= RR_RANGES_MAX && !mac_copyin(msg + 36, buf + 36, n * sizeof(mac_rr)))
        return KERN_INVALID_ARGUMENT;
    return restartable_register(msg);
}

/**
 * @brief mach_vm_deferred_reclamation_buffer_allocate (task routine 4822) as vm_reclaim.c answers it on macOS: len at
 * 32, max_len at 36; a zero-filled read-write ring of the 112-byte header and max_len 16-byte entries, rounded to a
 * page, anywhere; the sampling period is xnu's default 10 s in mach_absolute_time units. A second ring is
 * VM_RECLAIM_RESOURCE_SHORTAGE, as the Mac answered a second call (reclaimcap.c). The kernel reclaims ring entries
 * only under memory pressure or when asked; this layer never is under pressure, so it reclaims only on a flush.
 */
/* coverage: macos/mig 4822 */
static uint32_t reclaim_allocate(uint8_t *buf, uint32_t local, int32_t id)
{
    uint32_t len = 0, max_len = 0;
    memcpy(&len, buf + 32, 4);
    memcpy(&max_len, buf + 36, 4);
    int32_t kr = 0;
    uint64_t at = 0, period = 0;
    if (len == 0 || max_len == 0 || max_len < len) {
        kr = KERN_INVALID_ARGUMENT;
    } else if (g_reclaim_ring) {
        kr = VM_RECLAIM_RESOURCE_SHORTAGE;
    } else {
        at = mac_map_anon(0, RECLAIM_HEADER + (uint64_t)max_len * RECLAIM_ENTRY, 0, 1, 3);
        if (!at)
            kr = KERN_NO_SPACE;
        g_reclaim_ring = at;
        period = 10 * mac_tick_hz();
    }
    reply_head(buf, 52, local, id, kr);
    memcpy(buf + 36, &at, 8);
    memcpy(buf + 44, &period, 8);
    return 52;
}

/**
 * @brief task_get_special_port (task routine 3409; which at 32, after the NDR record) as the Mac answers an ordinary process
 * (runtime/tools/macos/specialport.c): the kernel port KERN_INVALID_CAPABILITY, the host port the host port, the
 * bootstrap port a send right to a port standing in for launchd's. Nothing behind it answers launchd's protocol yet: a
 * message to it is refused (MACH_SEND_INVALID_DEST) and named, as for any port the layer does not serve. Any other port is not answered (MIG_BAD_ID) and named.
 */
/* coverage: macos/mig 3409 */
static uint32_t special_port(uint8_t *buf, uint32_t local, int32_t id)
{
    int32_t which = 0;
    memcpy(&which, buf + 32, 4);
    switch (which) {
    case 1:
        reply_head(buf, 36, local, id, KERN_INVALID_CAPABILITY);
        return 36;
    case 2:
        return clock_service(buf, local, id, MAC_NAME_HOST);
    case 4:
        return clock_service(buf, local, id, MAC_NAME_BOOTSTRAP);
    default:
        rl_report_unknown(0x5350454349414c00ull ^ (uint64_t)(uint32_t)which, "macos",
                          "task_get_special_port %d is not answered (MIG_BAD_ID)", which);
        reply_head(buf, 36, local, id, MIG_BAD_ID);
        return 36;
    }
}

/**
 * @brief task_info (task routine 3405; flavor at 32, count at 36) for TASK_AUDIT_TOKEN, in the Mac's reply layout
 * (migcap.c: 72 bytes, the return code, a count of 8, then the token). The token is this process's: audit user, the
 * effective and real user and group, the process id; the audit session is the host session and the pid
 * version 1, a process the kernel has not reused. Any other flavor is not answered (MIG_BAD_ID) and named.
 */
/* coverage: macos/mig 3405 */
static uint32_t task_info_reply(uint8_t *buf, uint32_t local, int32_t id)
{
    int32_t flavor = 0;
    memcpy(&flavor, buf + 32, 4);
    if (flavor != TASK_AUDIT_TOKEN) {
        rl_report_unknown(0x5441534b494e0000ull ^ (uint64_t)(uint32_t)flavor, "macos",
                          "task_info flavor %d is not answered (MIG_BAD_ID)", flavor);
        reply_head(buf, 36, local, id, MIG_BAD_ID);
        return 36;
    }
    mh_identity ids;
    if (mh_ids(&ids) != 0) {
        reply_head(buf, 36, local, id, KERN_FAILURE);
        return 36;
    }
    uint32_t t[9] = { 8, ids.ruid, ids.euid, ids.egid, ids.ruid, ids.rgid, ids.pid, ids.sid, 1 };
    reply_head(buf, 72, local, id, 0);
    memcpy(buf + 36, t, sizeof t);
    return 72;
}

/** @brief Answers MIG request id sent to the kernel port of kind ko (object kid); returns the reply's size. */
static uint32_t answer(uint8_t *buf, mac_ko ko, uint64_t kid, int32_t id, uint32_t local)
{
    bool task = ko == MAC_KO_TASK, host = ko == MAC_KO_HOST, clock = ko == MAC_KO_CLOCK;
    if (task && id == TASK_INFO)
        return task_info_reply(buf, local, id);
    if (task && id == TASK_SET_SPECIAL_PORT) {
        reply_head(buf, 36, local, id, 0);
        return 36;
    }
    if (task && id == TASK_GET_SPECIAL_PORT)
        return special_port(buf, local, id);
    if (task && id == MACH_VM_MAP)
        return vm_map(buf, local, id);
    if (task && id == RECLAIM_ALLOCATE)
        return reclaim_allocate(buf, local, id);
    if (task && id == RESTARTABLE_SYNCHRONIZE) {
        reply_head(buf, 36, local, id, restartable_synchronize());
        return 36;
    }
    if (task && id == RESTARTABLE_REGISTER) {
        reply_head(buf, 36, local, id, restartable_register(buf));
        return 36;
    }
    if (task && id == SEMAPHORE_CREATE) {
        int32_t pv[2] = { 0, 0 };
        memcpy(pv, buf + 32, 8);
        uint32_t sem = mac_sem_create(pv[1]);
        if (sem)
            return send_right_reply(buf, local, id, sem);
        reply_head(buf, 36, local, id, 6);
        return 36;
    }
    if (host && id == HOST_GET_CLOCK_SERVICE) {
        int32_t which = -1;
        memcpy(&which, buf + 32, 4);
        if (which == 0)
            return clock_service(buf, local, id, MAC_NAME_SYSTEM_CLOCK);
        if (which == 1)
            return clock_service(buf, local, id, MAC_NAME_CALENDAR_CLOCK);
        reply_head(buf, 36, local, id, KERN_INVALID_ARGUMENT);
        return 36;
    }
    if (clock && id == CLOCK_GET_TIME)
        return clock_time(buf, kid, local, id);
    if (clock && id == CLOCK_GET_ATTRIBUTES) {
        int32_t flavor = 0;
        memcpy(&flavor, buf + 32, 4);
        if (flavor == CLOCK_GET_TIME_RES) {
            uint32_t v[2] = { 1, MAC_CLOCK_RES_NS };
            reply_head(buf, 44, local, id, 0);
            memcpy(buf + 36, v, sizeof v);
            return 44;
        }
        rl_report_unknown(0x434c4f434b000000ull ^ (uint64_t)flavor, "macos", "clock_get_attributes flavor %d is not answered (MIG_BAD_ID)",
                          flavor);
        reply_head(buf, 36, local, id, MIG_BAD_ID);
        return 36;
    }
    if (host && id == HOST_INFO) {
        int32_t flavor = 0;
        uint32_t cnt = 0;
        memcpy(&flavor, buf + 32, 4);
        memcpy(&cnt, buf + 36, 4);
        /* As xnu: a count below HOST_BASIC_INFO_COUNT but at least the old one (5) gets the old structure. */
        if (flavor == HOST_BASIC_INFO && cnt >= 5) {
            uint32_t n = cnt >= 12 ? 12 : 5;
            reply_head(buf, 40 + 4 * n, local, id, 0);
            memcpy(buf + 36, &n, 4);
            memcpy(buf + 40, g_host_basic, 4 * n);
            return 40 + 4 * n;
        }
        if (flavor == HOST_PRIORITY_INFO && cnt >= 8) {
            uint32_t n = 8;
            reply_head(buf, 72, local, id, 0);
            memcpy(buf + 36, &n, 4);
            memcpy(buf + 40, g_host_priority, sizeof g_host_priority);
            return 72;
        }
        rl_report_unknown(0x4d49470000000000ull ^ ((uint64_t)id << 16) ^ (uint64_t)flavor, "macos",
                          "host_info flavor %d is not answered (MIG_BAD_ID)", flavor);
    } else {
        rl_report_unknown(0x4d49470000000000ull ^ ((uint64_t)ko << 32) ^ (uint64_t)(uint32_t)id, "macos",
                          "MIG routine %d to the %s port is not answered (MIG_BAD_ID)", id, port_name(ko));
        if (rl_cfg()->trace_os) {
            uint32_t w[16] = { 0 };
            memcpy(w, buf, sizeof w);
            rl_log(RL_LOG_INFO, "macos", "  request %08x %08x %08x %08x %08x %08x | %08x %08x %08x %08x %08x %08x %08x %08x", w[0],
                   w[1], w[2], w[3], w[4], w[5], w[6], w[7], w[8], w[9], w[10], w[11], w[12], w[13]);
        }
    }
    reply_head(buf, 36, local, id, MIG_BAD_ID);
    return 36;
}

/** @brief A reply too large for the receive buffer: the kernel destroys it and delivers only its header, sized 24 and
 * keeping its bits, with a format-0 trailer, as the Mac does (oracle migport4.c), then MACH_RCV_TOO_LARGE. */
static uint64_t too_large(uint64_t buf, uint8_t *msg, uint32_t local, int32_t id, uint32_t receive)
{
    uint32_t h[8] = { 0, MSGH_HDR, 0, local, 0, (uint32_t)(id + 100), 0, 8 };
    memcpy(h, msg, 4);
    if (receive >= sizeof h)
        mac_copyout(buf, h, sizeof h);
    return MACH_RCV_TOO_LARGE;
}

uint64_t mac_mach_msg2(rl_ctx *c, const uint64_t a[8])
{
    (void)c;
    uint64_t buf = a[0], opt = a[1];
    uint32_t bits = (uint32_t)a[2], remote = (uint32_t)a[3], local = (uint32_t)(a[3] >> 32);
    int32_t id = (int32_t)(a[4] >> 32);
    (void)bits;
    if ((opt & 3) != 3 || (opt & 0x100000000ull)) {
        rl_report_unknown(0x4d53473200000000ull ^ opt, "macos", "mach_msg2 with options 0x%llx is not answered",
                          (unsigned long long)opt);
        return MACH_SEND_INVALID_DEST;
    }
    uint64_t kid = 0;
    mac_ko ko = mac_ipc_kobject(remote, &kid);
    if (ko == MAC_KO_NONE || ko == MAC_KO_BOOTSTRAP) {
        rl_report_unknown(0x4d53473201000000ull ^ remote, "macos", "mach_msg2 to port 0x%x (id %d) is not answered", remote, id);
        return MACH_SEND_INVALID_DEST;
    }
    uint8_t msg[36 + RR_RANGES_MAX * sizeof(mac_rr)] = { 0 };
    uint32_t send = (uint32_t)(a[2] >> 32), receive = (uint32_t)a[6];
    if (send < MSGH_HDR || !mac_copyin(msg, buf, send < sizeof msg ? send : sizeof msg))
        return MACH_SEND_INVALID_MEMORY;
    if (ko == MAC_KO_TASK && id == RESTARTABLE_REGISTER) {
        uint32_t n;
        memcpy(&n, msg + 32, sizeof n);
        if (send < 36 || (n <= RR_RANGES_MAX && send - 36 < n * sizeof(mac_rr)))
            return MACH_SEND_INVALID_MEMORY;
    }
    if (!mac_user_span(buf, receive < sizeof msg ? receive : sizeof msg, RL_VM_W))
        return MACH_RCV_INVALID_DATA;
    uint32_t size = 0, mr = 0;
    if (ko == MAC_KO_TASK && id >= 3200 && id <= 3242)
        size = mac_mig_port(msg, send, local, id, receive, &mr);
    else
        size = answer(msg, ko, kid, id, local);
    if (mr)
        return mr;
    if (receive < size + 8)
        return too_large(buf, msg, local, id, receive);
    trailer(msg, size);
    return mac_copyout(buf, msg, size + 8) ? 0 : MACH_RCV_INVALID_DATA;
}
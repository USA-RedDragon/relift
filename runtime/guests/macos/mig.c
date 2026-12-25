/**
 * @file mig.c
 * @brief Mach messages to the kernel's own ports (the task, thread and host ports): mach_msg2_trap with a send and a
 * receive, as libSystem's MIG stubs make it. The request is read from the guest buffer and the reply written back
 * into it in the layout the Mac's kernel delivers (runtime/tools/macos/migcap.c on Mac14,3, macOS 26.4.1): bits
 * 0x1200, no remote port, the reply port as the local port, id request + 100, the NDR record and the return code,
 * then a format-0 trailer of 8 bytes. The mach_port (mig_port.c), task (mig_task.c), thread_act (mig_thread.c),
 * mach_vm and vm_map (mig_vm.c), mach_host, processor and processor_set (mig_host.c), clock and clock_priv
 * (mig_clock.c), semaphore (sem.c), host_priv, host_security and task_access (mig_priv.c), mach_voucher
 * (mach_voucher.c) and mach_eventlink (mig_eventlink.c) subsystems answer their own ranges. A routine the layer does not answer gets the
 * kernel's own MIG_BAD_ID reply and is reported by name, so the next stop names itself.
 */
#include "mac_priv.h"
#include "mach_ipc.h"

#include <stdlib.h>
#include <string.h>

enum {
    MSGH_HDR = 24,
    MIG_BAD_ID = -303,
    MACH_SEND_INVALID_MEMORY = 0x1000000c,
    MACH_RCV_INVALID_DATA = 0x10004008,
    MACH_RCV_TOO_LARGE = 0x10004004,
    MACH_SEND_INVALID_DEST = 0x10000003,
    RESTARTABLE_REGISTER = 8000,
    RESTARTABLE_SYNCHRONIZE = 8001,
    KERN_NOT_SUPPORTED = 46,
    KERN_RESOURCE_SHORTAGE = 6,
    RR_RANGES_MAX = 64,
    RR_OFFSET_MAX = 4096,
    KERN_INVALID_ARGUMENT = 4,
};

/** @brief The largest request or reply the layer handles: a thread state of THREAD_STATE_MAX (1296) words after the
 * header, NDR, flavor and count, with its trailer. */
#define MIG_MSG_MAX 5248

/** @brief NDR_record as the Mac's kernel writes it (migcap.c). */
static const uint8_t g_ndr[8] = { 0, 0, 0, 0, 1, 0, 0, 0 };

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
    case MAC_KO_PSET: return "processor set";
    case MAC_KO_IOMAIN: return "IO main";
    case MAC_KO_VOUCHER: return "voucher";
    case MAC_KO_EVENTLINK: return "eventlink";
    default: return "kernel";
    }
}

/** @brief The restartable ranges the task registered (osfmk/kern/restartable.c), sorted by location. */
typedef struct mac_rr {
    uint64_t location;
    uint16_t length;
    uint16_t recovery_offs;
    uint32_t flags;
} mac_rr;

static mac_rr g_rr[RR_RANGES_MAX];
static uint32_t g_rr_count;

static int rr_cmp(const void *a, const void *b)
{
    uint64_t x = ((const mac_rr *)a)->location, y = ((const mac_rr *)b)->location;
    return x < y ? -1 : x > y;
}

/**
 * @brief task_restartable_ranges_synchronize (task routine 8001) as restartable.c does it: every other thread of the
 * task that is inside a registered range (strictly after its location, before its end) is reset to its recovery point.
 * Each thread is held until its context is whole (inside a trap or at a safe point, mig_thread.c), its pc looked up and
 * moved, then let go, so on return no other thread is still inside a range. KERN_ALREADY_WAITING while another
 * synchronize is in flight; KERN_SUCCESS with no ranges.
 */
/// coverage: macos/mig 8001
static int32_t restartable_synchronize(void) { return g_rr_count ? mac_thread_restart_ranges() : 0; }

/**
 * @brief task_restartable_ranges_register (task routine 8000) as xnu's release kernel answers it: the ranges (inline:
 * count at 32, 16-byte ranges from 36) are validated as _ranges_validate does, registered once (a second call, or a
 * call with more than one thread, is KERN_NOT_SUPPORTED), at most 64.
 */
/// coverage: macos/mig 8000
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
            r[i].location + r[i].recovery_offs < r[i].location || (i + 1 < n && end > r[i + 1].location))
            return KERN_INVALID_ARGUMENT;
    }
    if (g_rr_count || mac_thread_count() > 1)
        return KERN_NOT_SUPPORTED;
    memcpy(g_rr, r, n * sizeof *r);
    g_rr_count = n;
    return 0;
}

uint64_t mac_rr_lookup(uint64_t pc)
{
    uint32_t l = 0, r = g_rr_count;
    if (!r || pc <= g_rr[0].location || pc >= g_rr[r - 1].location + g_rr[r - 1].length)
        return 0;
    while (l < r) {
        uint32_t i = (l + r) / 2;
        if (pc <= g_rr[i].location)
            r = i;
        else if (g_rr[i].location + g_rr[i].length <= pc)
            l = i + 1;
        else
            return g_rr[i].location + g_rr[i].recovery_offs;
    }
    return 0;
}

void mac_rr_forget(void) { g_rr_count = 0; }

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

/** @brief Answers MIG request id sent to the kernel port of kind ko; returns the reply's size. */
static uint32_t answer(uint8_t *buf, mac_ko ko, int32_t id, uint32_t local)
{
    bool task = ko == MAC_KO_TASK;
    if (task && id == RESTARTABLE_SYNCHRONIZE) {
        reply_head(buf, 36, local, id, restartable_synchronize());
        return 36;
    }
    if (task && id == RESTARTABLE_REGISTER) {
        reply_head(buf, 36, local, id, restartable_register(buf));
        return 36;
    }
    rl_report_unknown(0x4d49470000000000ull ^ ((uint64_t)ko << 32) ^ (uint64_t)(uint32_t)id, "macos",
                      "MIG routine %d to the %s port is not answered (MIG_BAD_ID)", id, port_name(ko));
    if (rl_cfg()->trace_os) {
        uint32_t w[16] = { 0 };
        memcpy(w, buf, sizeof w);
        rl_log(RL_LOG_INFO, "macos", "  request %08x %08x %08x %08x %08x %08x | %08x %08x %08x %08x %08x %08x %08x %08x", w[0],
               w[1], w[2], w[3], w[4], w[5], w[6], w[7], w[8], w[9], w[10], w[11], w[12], w[13]);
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

_Static_assert(MIG_MSG_MAX >= 36 + RR_RANGES_MAX * sizeof(mac_rr), "restartable ranges fit");

uint64_t mac_mig_msg2(rl_ctx *c, const uint64_t a[8])
{
    uint64_t buf = a[0], opt = a[1];
    uint32_t bits = (uint32_t)a[2], remote = (uint32_t)a[3], local = (uint32_t)(a[3] >> 32);
    int32_t id = (int32_t)(a[4] >> 32);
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
    uint8_t msg[MIG_MSG_MAX] = { 0 };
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
    uint32_t size = 0, mr = 0, len = send < sizeof msg - 8 ? send : (uint32_t)sizeof msg - 8;
    if (ko == MAC_KO_TASK && id >= 3200 && id <= 3242)
        size = mac_mig_port(msg, len, local, id, receive, &mr);
    else if (id >= 3600 && id <= 3633)
        size = mac_mig_thread(c, msg, len, local, id, receive, ko, kid, &mr);
    else if (id >= 3400 && id <= 3465)
        size = mac_mig_task(msg, len, local, id, receive, ko, kid, &mr);
    else if ((id >= 4800 && id <= 4829) || (id >= 3800 && id <= 3833))
        size = mac_mig_vm(msg, len, local, id, receive, ko, &mr);
    else if ((id >= 200 && id <= 235) || (id >= 3000 && id <= 3005) || (id >= 4000 && id <= 4010))
        size = mac_mig_host(msg, len, local, id, receive, ko, kid, &mr);
    else if ((id >= 1000 && id <= 1002) || id == 1200 || id == 1201)
        size = mac_mig_clock(msg, len, local, id, receive, ko, kid, &mr);
    else if (id >= 617200 && id <= 617206)
        size = mac_mig_semaphore(msg, len, local, id, receive, &mr);
    else if ((id >= 400 && id <= 425) || id == 600 || id == 601 || (id >= 27000 && id <= 27002))
        size = mac_mig_priv(msg, len, local, id, receive, &mr);
    else if (id >= 5400 && id <= 5404)
        size = mac_mig_voucher(msg, len, local, id, receive, ko, kid, &mr);
    else if (id >= 716200 && id <= 716203)
        size = mac_mig_eventlink(c, msg, len, local, id, receive, bits, remote, ko, kid, &mr);
    else
        size = answer(msg, ko, id, local);
    if (mr)
        return mr;
    if (receive < size + 8)
        return too_large(buf, msg, local, id, receive);
    trailer(msg, size);
    return mac_copyout(buf, msg, size + 8) ? 0 : MACH_RCV_INVALID_DATA;
}
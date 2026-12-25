/**
 * @file mig_host.c
 * @brief The mach_host (200 to 235), processor (3000 to 3005) and processor_set (4000 to 4010) routines as the Mac
 * answers an ordinary process (oracle host1.c and host2.c on Mac14,3, macOS 26.4.1, arm64 and -arch x86_64): the
 * machine is the M2 the oracle ran on (8 CPUs, 16 KiB kernel pages, also for an x86_64 process), its live counters
 * (load, CPU ticks, memory) are the host's (mhost.h) in the Mac's units, and what needs host_priv is refused as the Mac
 * refuses it. The default processor set and the IO main port are one kernel port each, handed out again under the same
 * name. A task cannot get a processor port, so every processor routine fails its conversion.
 */
#include "mach_vm.h"
#include "mhost.h"
#include "mig_req.h"
#include "mig_zones.h"

#include <stdlib.h>

enum {
    KERN_INVALID_ARGUMENT = 4,
    KERN_FAILURE = 5,
    KERN_RESOURCE_SHORTAGE = 6,
    KERN_NO_ACCESS = 8,
    KERN_INVALID_CAPABILITY = 20,
    KERN_INVALID_HOST = 22,
    KERN_NOT_SUPPORTED = 46,
    NCPU = 8,
    MAC_PAGE_KERNEL = 0x4000,
    LOAD_SCALE = 1000,
    HOST_INFO_MAX = 68,
    HOST_INFO64_MAX = 256,
    PSET_INFO_MAX = 5,
    NOTIFY_MAX = 64,
    MAP_MEM_NAMED_CREATE = 0x020000,
    VOUCHER_RECIPES_MAX = 5120,
};

/** @brief host_info(HOST_BASIC_INFO) on the Mac (hostbasic.c): max and available CPUs, memory_size (32-bit), cpu_type,
 * cpu_subtype, cpu_threadtype, physical and logical CPUs and their maxima, max_mem (64-bit). An x86_64 process is told
 * an x86-64 CPU (CPU_TYPE_X86_64, CPU_SUBTYPE_X86_ARCH1), an arm64 one the M2 (CPU_TYPE_ARM64, CPU_SUBTYPE_ARM64E). */
static const uint32_t g_host_basic[12] = {
    8, 8, 0xe0c54000u,
#if defined(RL_MAC_X64)
    0x00000007, 4,
#else
    0x0100000c, 2,
#endif
    0, 8, 8, 8, 8, 0, 2,
};

/** @brief host_info(HOST_PRIORITY_INFO) on the Mac: kernel, system, server, user, depress, idle, minimum, maximum. */
static const uint32_t g_host_priority[8] = { 0x50, 0x50, 0x40, 0x1f, 0, 0, 0, 0x4f };

/** @brief host_kernel_version on the Mac, the same for both architectures. */
static const char g_version[] =
    "Darwin Kernel Version 25.4.0: Thu Mar 19 19:33:09 PDT 2026; root:xnu-12377.101.15~1/RELEASE_ARM64_T8112";

static mac_right g_pset, g_iomain;
static mac_right g_notify[NOTIFY_MAX];

void mac_mig_host_forget(void)
{
    g_pset = g_iomain = (mac_right){ 0, 0 };
    memset(g_notify, 0, sizeof g_notify);
}

/** @brief The kernel's own send right to a port of kind ko standing for id, made once. */
static mac_right held(mac_right *slot, mac_ko ko)
{
    if (!slot->port) {
        uint32_t name = mac_ipc_kernel_send(ko, 0);
        if (name && mac_ipc_copyin(name, MAC_MSGT_MOVE_SEND, slot))
            slot->port = 0;
    }
    return mac_ipc_right_copy(*slot);
}

/** @brief A new send right to the port the space's send right name denotes (none when it is no send right). */
static mac_right named(uint32_t name)
{
    mac_right r = { 0, 0 };
    if (mac_ipc_copyin(name, MAC_MSGT_COPY_SEND, &r))
        r.port = 0;
    return r;
}

/** @brief A reply of n words after the count: the count, then w (host_info and host_statistics' layout). */
static uint32_t counted(req *q, const uint32_t *w, uint32_t n)
{
    uint32_t size = 40 + 4 * n;
    head(q, size, false);
    put_ndr(q->b + HDR);
    wr32(q, BODY, 0);
    wr32(q, 36, n);
    if (n)
        memcpy(q->b + 40, w, 4 * n);
    return size;
}

static uint32_t trunc32(uint64_t v) { return v > 0xffffffffu ? 0xffffffffu : (uint32_t)v; }

static void put64w(uint32_t *w, uint32_t at, uint64_t v)
{
    w[at] = (uint32_t)v;
    w[at + 1] = (uint32_t)(v >> 32);
}

/// coverage: macos/mig 200
static uint32_t host_info(req *q, uint32_t flavor, uint32_t cnt)
{
    uint32_t w[HOST_INFO_MAX] = { 0 };
    switch (flavor) {
    case 1:
        if (cnt < 5)
            return ret_only(q, KERN_FAILURE);
        return counted(q, g_host_basic, cnt >= 12 ? 12 : 5);
    case 3:
        if (cnt < 2)
            return ret_only(q, KERN_FAILURE);
        w[0] = w[1] = 10;
        return counted(q, w, 2);
    case 5:
        if (cnt < 8)
            return ret_only(q, KERN_FAILURE);
        return counted(q, g_host_priority, 8);
    case 7:
    case 8: return counted(q, w, 0);
    case 9:
        if (cnt < HOST_INFO_MAX)
            return ret_only(q, KERN_FAILURE);
        return counted(q, w, HOST_INFO_MAX);
    case 10: return ret_only(q, KERN_NOT_SUPPORTED);
    case 11:
        if (cnt < 1)
            return ret_only(q, KERN_FAILURE);
        return counted(q, w, 1);
    case 12:
        if (cnt < 2)
            return ret_only(q, KERN_FAILURE);
        w[0] = g_host_basic[3];
        w[1] = g_host_basic[4];
        return counted(q, w, 2);
    default: return ret_only(q, KERN_INVALID_ARGUMENT);
    }
}

/** @brief The host's CPU ticks folded onto the Mac's 8 CPUs (a host with fewer repeats them), user, system, idle and
 * nice per CPU; false when the host gives none. */
static bool cpu_ticks(uint32_t out[NCPU][4])
{
    enum { HOST_MAX = 512 };
    static uint64_t t[HOST_MAX * 4];
    int64_t n = mh_cpu_ticks(t, HOST_MAX);
    memset(out, 0, sizeof(uint32_t) * NCPU * 4);
    if (n <= 0)
        return false;
    if (n > HOST_MAX)
        n = HOST_MAX;
    uint64_t sum[NCPU][4] = { { 0 } };
    for (int64_t j = 0; j < (n < NCPU ? NCPU : n); j++)
        for (int k = 0; k < 4; k++)
            sum[j % NCPU][k] += t[4 * (j % n) + k];
    for (int i = 0; i < NCPU; i++)
        for (int k = 0; k < 4; k++)
            out[i][k] = (uint32_t)sum[i][k];
    return true;
}

/** @brief The load averages and mach factors (LOAD_SCALE fixed point): the mach factor is the share of the 8 CPUs left
 * idle by the load, as xnu's compute_mach_factor counts it. */
static void load(uint32_t avg[3], uint32_t factor[3])
{
    double l[3] = { 0, 0, 0 };
    mh_load_avg(l);
    for (int i = 0; i < 3; i++) {
        double v = l[i] * LOAD_SCALE;
        avg[i] = v < 0 ? 0 : v > 4e9 ? 0xffffffffu : (uint32_t)v;
        factor[i] = avg[i] >= NCPU * LOAD_SCALE ? 0 : NCPU * LOAD_SCALE - avg[i];
    }
}

static uint32_t pages(uint64_t bytes) { return trunc32(bytes / MAC_PAGE_KERNEL); }

/** @brief vm_statistics64 of the host in 16 KiB pages (40 words, HOST_VM_INFO64's latest revision the Mac fills). */
static void vm64(uint32_t w[40])
{
    mh_vmstat v;
    mh_vm_stats(&v);
    memset(w, 0, 40 * 4);
    w[0] = pages(v.free + v.speculative);
    w[1] = pages(v.active);
    w[2] = pages(v.inactive);
    w[3] = pages(v.wired + v.throttled);
    put64w(w, 4, v.zero_fill);
    put64w(w, 6, v.reactivations);
    put64w(w, 8, v.pageins);
    put64w(w, 10, v.pageouts);
    put64w(w, 12, v.faults);
    put64w(w, 14, v.cow_faults);
    put64w(w, 16, v.lookups);
    put64w(w, 18, v.hits);
    put64w(w, 20, v.purges);
    w[22] = pages(v.purgeable);
    w[23] = pages(v.speculative);
    put64w(w, 24, v.decompressions);
    put64w(w, 26, v.compressions);
    put64w(w, 28, v.swapins);
    put64w(w, 30, v.swapouts);
    w[32] = pages(v.compressor);
    w[33] = pages(v.throttled);
    w[34] = pages(v.external);
    w[35] = pages(v.internal);
    put64w(w, 36, v.uncompressed);
    put64w(w, 38, v.swapped);
}

/**
 * @brief host_statistics (216) and host_statistics64 (219): HOST_LOAD_INFO, HOST_VM_INFO (in its revisions by count),
 * HOST_CPU_LOAD_INFO and HOST_EXPIRED_TASK_INFO; host_statistics64 adds HOST_VM_INFO64 (by count) and
 * HOST_EXTMOD_INFO64. HOST_VM_COMPRESSOR_Q_LENS is the release kernel's KERN_NOT_SUPPORTED for an arm64 process, and
 * zeros for an x86_64 one, as Rosetta answers. The expired-task and external-modification totals are 0: relift keeps
 * no other tasks.
 */
/// coverage: macos/mig 216 219
static uint32_t host_statistics(req *q, uint32_t flavor, uint32_t cnt, bool is64)
{
    uint32_t w[40] = { 0 };
    switch (flavor) {
    case 1:
        if (cnt < 6)
            return ret_only(q, KERN_FAILURE);
        load(w, w + 3);
        return counted(q, w, 6);
    case 2: {
        if (cnt < 12)
            return ret_only(q, KERN_FAILURE);
        uint32_t v[40];
        vm64(v);
        for (int i = 0; i < 4; i++)
            w[i] = v[i];
        for (int i = 0; i < 8; i++)
            w[4 + i] = trunc32((uint64_t)v[4 + 2 * i] | (uint64_t)v[5 + 2 * i] << 32);
        w[12] = v[22];
        w[13] = trunc32((uint64_t)v[20] | (uint64_t)v[21] << 32);
        w[14] = v[23];
        return counted(q, w, cnt >= 15 ? 15 : cnt >= 14 ? 14 : 12);
    }
    case 3: {
        if (cnt < 4)
            return ret_only(q, KERN_FAILURE);
        uint32_t t[NCPU][4];
        cpu_ticks(t);
        for (int i = 0; i < NCPU; i++)
            for (int k = 0; k < 4; k++)
                w[k] += t[i][k];
        return counted(q, w, 4);
    }
    case 4:
        if (!is64)
            return ret_only(q, KERN_INVALID_ARGUMENT);
        if (cnt < 24)
            return ret_only(q, KERN_FAILURE);
        vm64(w);
        return counted(q, w, cnt >= 40 ? 40 : cnt >= 38 ? 38 : 24);
    case 5:
        if (!is64)
            return ret_only(q, KERN_INVALID_ARGUMENT);
        if (cnt < 12)
            return ret_only(q, KERN_FAILURE);
        return counted(q, w, 12);
    case 6:
        if (cnt < 12)
            return ret_only(q, KERN_FAILURE);
        return counted(q, w, cnt >= 26 ? 26 : 12);
    case 7:
#if defined(RL_MAC_X64)
        return counted(q, w, 17);
#else
        return ret_only(q, is64 ? KERN_NOT_SUPPORTED : KERN_INVALID_ARGUMENT);
#endif
    default: return ret_only(q, KERN_INVALID_ARGUMENT);
    }
}

/** @brief host_kernel_version: the string after an offset word and its length (the terminator counted). */
/// coverage: macos/mig 201
static uint32_t kernel_version(req *q)
{
    uint32_t n = (uint32_t)sizeof g_version, size = 44 + ((n + 3) & ~3u);
    head(q, size, false);
    put_ndr(q->b + HDR);
    wr32(q, BODY, 0);
    wr32(q, 36, 0);
    wr32(q, 40, n);
    memset(q->b + 44, 0, size - 44);
    memcpy(q->b + 44, g_version, n);
    return size;
}

/// coverage: macos/mig 202
static uint32_t page_size(req *q)
{
    uint32_t w[2] = { MAC_PAGE_KERNEL, 0 };
    return ret_words(q, 0, w, 2);
}

/**
 * @brief mach_memory_object_memory_entry (203) and its _64 form (215): the pager must come as a send right; with
 * internal TRUE and a size the kernel makes a fresh anonymous named entry of that size and permission (mach_vm.c), as
 * the Mac does whatever port the pager names. internal FALSE or size 0 is KERN_INVALID_ARGUMENT.
 */
/// coverage: macos/mig 203 215
static uint32_t memory_entry(req *q)
{
    if (!complex_ok(q, 64))
        return fail(q, MIG_BAD_ARGUMENTS);
    if (q->b[39] != DESC_PORT || q->b[38] != MAC_MSGT_MOVE_SEND)
        return fail(q, MIG_TYPE_ERROR);
    drop_rights(q);
    uint32_t internal = rd32(q, 48), perm = rd32(q, 60);
    uint64_t size = rd64(q, 52);
    if (!internal || !size)
        return ret_only(q, KERN_INVALID_ARGUMENT);
    uint32_t id = 0;
    int32_t kr = mac_vm_make_entry(&size, 0, (int32_t)(MAP_MEM_NAMED_CREATE | (perm & 7)), -1, &id);
    if (kr)
        return ret_only(q, kr);
    uint32_t name = mac_ipc_kernel_send(MAC_KO_MEMENTRY, id);
    if (!name) {
        mac_vm_entry_gone(id);
        return ret_only(q, KERN_FAILURE);
    }
    head(q, 40, true);
    uint32_t d[4] = { 1, name, 0, (uint32_t)MAC_MSGT_MOVE_SEND << 16 };
    memcpy(q->b + HDR, d, sizeof d);
    return 40;
}

/**
 * @brief host_processor_info (204): PROCESSOR_BASIC_INFO (5 words per CPU: the M2's type and subtype, running, slot,
 * master; the same for an x86_64 process) or PROCESSOR_CPU_LOAD_INFO (the host's ticks per CPU), out of line for the
 * Mac's 8 CPUs; any other flavor is KERN_FAILURE.
 */
/// coverage: macos/mig 204
static uint32_t processor_info(req *q, uint32_t flavor)
{
    uint32_t w[NCPU * 5];
    uint32_t per = flavor == 1 ? 5 : flavor == 2 ? 4 : 0;
    if (!per)
        return ret_only(q, KERN_FAILURE);
    if (flavor == 1) {
        for (uint32_t i = 0; i < NCPU; i++) {
            uint32_t b[5] = { 0x0100000c, 2, 1, i, i == 0 };
            memcpy(w + 5 * i, b, sizeof b);
        }
    } else {
        uint32_t t[NCPU][4];
        cpu_ticks(t);
        memcpy(w, t, sizeof t);
    }
    uint32_t bytes = NCPU * per * 4;
    uint64_t at = fits(q, 60) ? map_out(w, bytes) : 0;
    head(q, 60, true);
    wr32(q, HDR, 1);
    ool_desc(q, 28, at, bytes);
    put_ndr(q->b + 44);
    wr32(q, 52, NCPU);
    wr32(q, 56, NCPU * per);
    return 60;
}

/** @brief host_get_io_main (205) and processor_set_default (213): a send right to the one IO main port (kobject 19)
 * or default processor set name port (kobject 7). */
/// coverage: macos/mig 205 213
static uint32_t one_port(req *q, mac_right *slot, mac_ko ko) { return port_reply(q, held(slot, ko)); }

/** @brief A reply of n out-of-line arrays (data[i], size[i] bytes, count[i] entries each) after the descriptors. */
static uint32_t lists(req *q, uint32_t n, uint8_t *const *data, const uint32_t *size, const uint32_t *count)
{
    uint32_t total = 28 + 16 * n + 8 + 4 * n;
    bool fit = fits(q, total);
    head(q, total, true);
    wr32(q, HDR, n);
    for (uint32_t i = 0; i < n; i++)
        ool_desc(q, 28 + 16 * i, fit ? map_out(data[i], size[i]) : 0, size[i]);
    put_ndr(q->b + 28 + 16 * n);
    for (uint32_t i = 0; i < n; i++)
        wr32(q, 36 + 16 * n + 4 * i, count[i]);
    return total;
}

/**
 * @brief The out-of-line lists a task may read, laid out as the Mac's: lock groups (218: 264-byte lockgroup_info_t,
 * the name then 25 counters), zones (220: 80-byte names and 64-byte mach_zone_info_t) and memory info (227, and the
 * redacted 235 the same for a process: the zone lists, then 176-byte mach_memory_info_t rows). The names, element
 * sizes, exhaustible flags and memory-info flags, sites, tags and names are the Mac's (mig_zones.c); relift's host has
 * no kernel zones, lock groups or wired sites of its own, so every count, size and counter is 0.
 */
/// coverage: macos/mig 218 220 227 235
static uint32_t kernel_lists(req *q, int32_t id)
{
    uint8_t *d[3] = { NULL, NULL, NULL };
    uint32_t size[3] = { 0, 0, 0 }, count[3] = { 0, 0, 0 }, n = 0;
    if (id == 218) {
        size[0] = MAC_LOCKGROUPS * 264;
        count[0] = MAC_LOCKGROUPS;
        n = 1;
    } else {
        size[0] = MAC_ZONES * 80;
        size[1] = MAC_ZONES * 64;
        count[0] = count[1] = MAC_ZONES;
        n = 2;
        if (id != 220) {
            size[2] = MAC_MEMROWS * 176;
            count[2] = MAC_MEMROWS;
            n = 3;
        }
    }
    for (uint32_t i = 0; i < n; i++)
        if (!(d[i] = calloc(1, size[i]))) {
            for (uint32_t j = 0; j < i; j++)
                free(d[j]);
            return ret_only(q, KERN_RESOURCE_SHORTAGE);
        }
    if (id == 218) {
        for (uint32_t i = 0; i < MAC_LOCKGROUPS; i++)
            memcpy(d[0] + 264 * i, g_mac_lockgroups[i], strlen(g_mac_lockgroups[i]));
    } else {
        for (uint32_t i = 0; i < MAC_ZONES; i++) {
            memcpy(d[0] + 80 * i, g_mac_zones[i].name, strlen(g_mac_zones[i].name));
            uint64_t es = g_mac_zones[i].elem_size, ex = g_mac_zones[i].exhaustible;
            memcpy(d[1] + 64 * i + 24, &es, 8);
            memcpy(d[1] + 64 * i + 48, &ex, 8);
        }
        for (uint32_t i = 0; n == 3 && i < MAC_MEMSITES; i++) {
            const mac_memsite *m = &g_mac_memsites[i];
            uint8_t *r = d[2] + 176 * m->index;
            uint64_t flags = m->flags, site = m->site;
            memcpy(r, &flags, 8);
            memcpy(r + 8, &site, 8);
            memcpy(r + 64, &m->tag, 2);
            memcpy(r + 66, &m->zone, 2);
            memcpy(r + 96, m->name, strlen(m->name));
        }
    }
    uint32_t total = lists(q, n, d, size, count);
    for (uint32_t i = 0; i < n; i++)
        free(d[i]);
    return total;
}

/**
 * @brief host_request_notification (217): the notify port must come as a send-once right; HOST_NOTIFY_CALENDAR_CHANGE
 * (0) and HOST_NOTIFY_CALENDAR_SET (1) register it, once per port (KERN_INVALID_CAPABILITY for a port that has one,
 * as the Mac answers). relift never changes the host's calendar, so no notification is ever sent.
 */
/// coverage: macos/mig 217
static uint32_t request_notification(req *q)
{
    if (!complex_ok(q, 52))
        return fail(q, MIG_BAD_ARGUMENTS);
    if (q->b[39] != DESC_PORT || q->b[38] != MAC_MSGT_MOVE_SEND_ONCE)
        return fail(q, MIG_TYPE_ERROR);
    mac_right r = q->r[0];
    if (r.port == 0 || r.port == 0xffffffffu)
        return fail(q, KERN_INVALID_CAPABILITY);
    if (rd32(q, 48) > 1)
        return fail(q, KERN_INVALID_ARGUMENT);
    int slot = -1;
    for (int i = 0; i < NOTIFY_MAX; i++) {
        if (mac_ipc_right_same(g_notify[i], r))
            return fail(q, KERN_INVALID_CAPABILITY);
        if (!g_notify[i].port && slot < 0)
            slot = i;
    }
    if (slot < 0)
        return fail(q, KERN_INVALID_CAPABILITY);
    g_notify[slot] = r;
    q->nr = 0;
    return ret_only(q, 0);
}

/** @brief host_create_mach_voucher (222): the recipes inline (count at 32, bytes from 36); a send right to the voucher
 * they make (mach_voucher.c), none for an empty list, or the recipes' error. */
/// coverage: macos/mig 222
static uint32_t create_voucher(req *q)
{
    uint32_t n = q->len >= 36 ? rd32(q, BODY) : 0;
    if (q->len < 36 || n > VOUCHER_RECIPES_MAX || q->len != 36 + ((n + 3) & ~3u) ||
        (rd32(q, 0) & (uint32_t)BITS_COMPLEX))
        return fail(q, MIG_BAD_ARGUMENTS);
    mac_right v;
    int32_t kr = mac_voucher_create(q->b + 36, n, &v);
    if (kr)
        return ret_only(q, kr);
    return port_reply(q, v);
}

/** @brief The host routines an unprivileged task gets a plain answer from: kmod_get_info (207) and
 * host_set_multiuser_config_flags (228) are KERN_NOT_SUPPORTED, host_virtual_physical_table_info (209) and
 * mach_zone_get_zlog_zones (233) KERN_FAILURE, mach_zone_force_gc (221) KERN_SUCCESS, host_set_atm_diagnostic_flag
 * (225) KERN_NO_ACCESS, the zone queries 231, 232 and 234 KERN_INVALID_HOST or KERN_FAILURE (they need host_priv). */
/// coverage: macos/mig 207 209 221 225 228 231 232 233 234
static uint32_t refused(req *q, int32_t kr) { return ret_only(q, kr); }

/** @brief processor_set_create (214) and the voucher attribute managers (223, 224) are gone from the Mac's kernel:
 * MIG_BAD_ID. */
static uint32_t gone(req *q) { return fail(q, MIG_BAD_ID); }

/// coverage: macos/mig 206
static uint32_t clock_service(req *q)
{
    uint32_t which = rd32(q, BODY);
    if (which > 1)
        return ret_only(q, KERN_INVALID_ARGUMENT);
    return port_reply(q, named(which ? MAC_NAME_CALENDAR_CLOCK : MAC_NAME_SYSTEM_CLOCK));
}

/** @brief The size every host routine's request has (header, NDR, fields), complex or not; 0 for none it answers
 * (a variable-sized one checks itself). */
static uint32_t host_size(int32_t id, bool *complex)
{
    *complex = id == 203 || id == 215 || id == 217;
    switch (id) {
    case 200:
    case 216:
    case 219: return 40;
    case 204:
    case 206:
    case 225:
    case 228: return 36;
    case 203:
    case 215: return 64;
    case 217: return 52;
    case 231:
    case 234: return 112;
    case 201:
    case 202:
    case 205:
    case 207:
    case 209:
    case 213:
    case 218:
    case 220:
    case 221:
    case 227:
    case 232:
    case 233:
    case 235: return 24;
    default: return 0;
    }
}

static uint32_t host_routine(req *q, bool host)
{
    int32_t id = q->id;
    if (id == 214 || id == 223 || id == 224 || id == 208 || (id >= 210 && id <= 212) || id == 226 || id == 229 ||
        id == 230)
        return gone(q);
    if (id == 222)
        return host ? create_voucher(q) : fail(q, KERN_INVALID_ARGUMENT);
    bool complex = false;
    uint32_t size = host_size(id, &complex);
    if (complex ? !complex_ok(q, size) : !simple_ok(q, size))
        return fail(q, MIG_BAD_ARGUMENTS);
    if (!host)
        return fail(q, id == 218 || id == 220 || id == 227 || id == 235 ? KERN_INVALID_HOST : KERN_INVALID_ARGUMENT);
    uint32_t a = rd32(q, BODY), b = q->len >= 40 ? rd32(q, 36) : 0;
    switch (id) {
    case 200: return host_info(q, a, b > HOST_INFO_MAX ? HOST_INFO_MAX : b);
    case 201: return kernel_version(q);
    case 202: return page_size(q);
    case 203:
    case 215: return memory_entry(q);
    case 204: return processor_info(q, a);
    case 205: return one_port(q, &g_iomain, MAC_KO_IOMAIN);
    case 206: return clock_service(q);
    case 207: return refused(q, KERN_NOT_SUPPORTED);
    case 209: return refused(q, KERN_FAILURE);
    case 213: return one_port(q, &g_pset, MAC_KO_PSET);
    case 216: return host_statistics(q, a, b > HOST_INFO_MAX ? HOST_INFO_MAX : b, false);
    case 217: return request_notification(q);
    case 218: return kernel_lists(q, id);
    case 219: return host_statistics(q, a, b > HOST_INFO64_MAX ? HOST_INFO64_MAX : b, true);
    case 220: return kernel_lists(q, id);
    case 221: return refused(q, 0);
    case 225: return refused(q, KERN_NO_ACCESS);
    case 227:
    case 235: return kernel_lists(q, id);
    case 228: return refused(q, KERN_NOT_SUPPORTED);
    case 231:
    case 232: return refused(q, KERN_INVALID_HOST);
    case 233:
    case 234: return refused(q, KERN_FAILURE);
    default: return gone(q);
    }
}

/** @brief processor_set_info (4009) on the default set's name port: PROCESSOR_SET_BASIC_INFO (8 CPUs, POLICY_TIMESHARE)
 * and the default and limit priorities of the three policies, with a send right to the host port. */
/// coverage: macos/mig 4009
static uint32_t pset_info(req *q, uint32_t flavor, uint32_t cnt)
{
    uint32_t w[2] = { 0, 0 }, n = 1;
    switch (flavor) {
    case 5:
        w[0] = NCPU;
        w[1] = 1;
        n = 2;
        break;
    case 10:
    case 30: w[0] = 31; break;
    case 20:
        w[0] = 31;
        w[1] = 1;
        n = 2;
        break;
    case 11:
    case 21:
    case 31: w[0] = 95; break;
    default: return ret_only(q, KERN_INVALID_ARGUMENT);
    }
    if (cnt < n)
        return ret_only(q, KERN_FAILURE);
    uint32_t size = 52 + 4 * n, name = 0;
    if (fits(q, size))
        name = mac_ipc_copyout(named(MAC_NAME_HOST));
    head(q, size, true);
    uint32_t d[4] = { 1, name, 0, (uint32_t)MAC_MSGT_MOVE_SEND << 16 };
    memcpy(q->b + HDR, d, sizeof d);
    put_ndr(q->b + 40);
    wr32(q, 48, n);
    memcpy(q->b + 52, w, 4 * n);
    return size;
}

/** @brief processor_set_statistics (4000): PROCESSOR_SET_LOAD_INFO, this task and its threads with the host's load. */
/// coverage: macos/mig 4000
static uint32_t pset_statistics(req *q, uint32_t flavor, uint32_t cnt)
{
    if (flavor != 4)
        return ret_only(q, KERN_INVALID_ARGUMENT);
    if (cnt < 4)
        return ret_only(q, KERN_FAILURE);
    uint32_t avg[3], factor[3];
    load(avg, factor);
    uint32_t w[4] = { 1, mac_thread_ports(NULL, 0), avg[0], factor[0] };
    return counted(q, w, 4);
}

/** @brief The privileged processor_set routines on the name port (the only one a task gets): processor_set_tasks
 * (4005) and its flavored form (4010) are KERN_INVALID_ARGUMENT; destroy, max_priority, the policy calls, threads and
 * stack_usage (4001 to 4004, 4006 to 4008) are gone from the Mac's kernel (MIG_BAD_ID). */
/// coverage: macos/mig 4005 4010
static uint32_t pset_refused(req *q) { return q->id == 4005 || q->id == 4010 ? ret_only(q, KERN_INVALID_ARGUMENT) : gone(q); }

static uint32_t pset_routine(req *q, bool pset)
{
    int32_t id = q->id;
    if (id != 4000 && id != 4005 && id != 4009 && id != 4010)
        return pset_refused(q);
    uint32_t size = id == 4005 ? 24 : id == 4010 ? 36 : 40;
    if (!simple_ok(q, size))
        return fail(q, MIG_BAD_ARGUMENTS);
    if (!pset || id == 4005 || id == 4010)
        return ret_only(q, KERN_INVALID_ARGUMENT);
    uint32_t a = rd32(q, BODY), b = rd32(q, 36);
    if (b > PSET_INFO_MAX)
        b = PSET_INFO_MAX;
    return id == 4000 ? pset_statistics(q, a, b) : pset_info(q, a, b);
}

/** @brief The processor routines (3000 to 3005): a task holds no processor port, so each fails converting its target
 * (KERN_INVALID_ARGUMENT), but processor_assign, which the Mac's kernel no longer does, is KERN_FAILURE. */
/// coverage: macos/mig 3000 3001 3002 3003 3004 3005
static uint32_t processor_routine(req *q) { return fail(q, q->id == 3004 ? KERN_FAILURE : KERN_INVALID_ARGUMENT); }

uint32_t mac_mig_host(uint8_t *buf, uint32_t len, uint32_t local, int32_t id, uint32_t rcv, mac_ko ko, uint64_t kid,
                      uint32_t *mr)
{
    (void)kid;
    req q;
    if ((*mr = req_begin(&q, buf, len, local, id, rcv)) != 0)
        return 0;
    if (id >= 3000 && id <= 3005)
        return processor_routine(&q);
    if (id >= 4000 && id <= 4010)
        return pset_routine(&q, ko == MAC_KO_PSET);
    return host_routine(&q, ko == MAC_KO_HOST);
}

/**
 * @file ampr.c
 * @brief PS5 AMPR guest command-buffer construction; no command execution.
 * Object fields and zero-mode write records are from obSCEne de5efc40
 * (MIT option), hardware reports 20261013-172400:18119-18723 and
 * 20261017-gt-census:2030-2081,2449-2455.
 */
#include "hle_handlers.h"
#include "orbis_int.h"
#include <stdatomic.h>
#include <stdlib.h>

#define AMPR_EBUSY UINT32_C(0x80020010)
#define AMPR_EINVAL UINT32_C(0x80020016)

typedef struct ampr_object {
    uint32_t unknown, used, count, capacity;
    uint64_t buffer;
} ampr_object;

_Static_assert(sizeof(ampr_object) == 24 && offsetof(ampr_object, buffer) == 16, "AMPR guest object layout");

static uint32_t ampr_u32(uint32_t value)
{
    return RL_HOST_BE ? __builtin_bswap32(value) : value;
}

static uint64_t ampr_u64(uint64_t value)
{
    return RL_HOST_BE ? __builtin_bswap64(value) : value;
}

static bool overlap(uint64_t a, uint64_t an, uint64_t b, uint64_t bn)
{
    return a < b ? b - a < an : a - b < bn;
}

#include "apr_commands.inc"

static _Noreturn void set_stop(const rl_orbis_call *k, const char *reason)
{
    rl_orbis_stop_import_args(k->a, "orbis-ampr", "sceAmprCommandBufferSetBuffer", reason);
}

static _Noreturn void write_stop(const rl_orbis_call *k, const char *reason)
{
    rl_orbis_stop_import_args(k->a, "orbis-ampr", "sceAmprCommandBufferWriteAddress_04_00", reason);
}

/** @brief obSCEne de5efc40 reports 20261013-172400:26160,
 * 20261013-184500:26311 and 20261014-004800:17860 agree for all zeros.
 * Neither a successful donation nor a mapper pool follows from this. */
uint64_t h_sceAmprAmmGiveDirectMemory(rl_orbis_call *k)
{
    const char *name = "sceAmprAmmGiveDirectMemory";
    const uint64_t *a = k->a;
    if (!(a[0] | a[1] | a[2] | a[3] | a[4] | a[5]))
        return AMPR_EINVAL;
    if (!rl_orbis_ps5_space() || !rl_orbis_local_control(name))
        rl_orbis_stop_import_args(a, "orbis-ampr", name, "unverified direct-memory donation; local assumption disabled");
    uint64_t pool = rl_orbis_direct_pool();
    const uint64_t unit = UINT64_C(2) << 20;
    bool writable = a[5] && !(a[5] & 7) && rl_orbis_guest_accessible(a[5], 8, RL_VM_W);
    if (a[0] || !pool || !a[1] || a[1] > pool || !a[2] || a[2] > a[1] || !a[3] || a[3] > a[2] ||
        ((a[1] | a[2]) & (a[3] - 1)) || ((a[1] | a[2] | a[3]) & (unit - 1)) ||
        (a[3] & (a[3] - 1)) || a[4] != 1 || !writable)
        rl_orbis_stop_import_args(a, "orbis-ampr", name, "unverified donation shape");
    int rc = rl_orbis_amm_give(a[1], a[2], a[3], a[5]);
    if (rc)
        rl_orbis_stop_import_args(a, "orbis-ampr", name, "no aligned mapper allocation or output publication failed");
    static atomic_bool logged;
    if (!atomic_exchange(&logged, true))
        rl_log(RL_LOG_WARN, "orbis-assume", "%s: LOCAL ONLY; assumed usage 1 first-fit donation and zero return", name);
    return 0;
}

uint64_t h_sceAmprAmmGetVirtualAddressRanges(rl_orbis_call *k)
{
    const char *name = "sceAmprAmmGetVirtualAddressRanges";
    if (!rl_orbis_local_control(name) || !rl_orbis_ps5_space() || rl_orbis_vm()->size != RL_AMM_END)
        rl_orbis_stop_import_args(k->a, "orbis-ampr", name, "AMM reservation and return not enabled");
    for (unsigned i = 0; i < 4; ++i) {
        uint64_t addr = k->a[i];
        if (!addr || (addr & 7) || !rl_orbis_guest_accessible(addr, 8, RL_VM_W))
            rl_orbis_stop_import_args(k->a, "orbis-ampr", name, "invalid AMM bounds output");
        for (unsigned j = 0; j < i; ++j)
            if (addr == k->a[j])
                rl_orbis_stop_import_args(k->a, "orbis-ampr", name, "aliased AMM bounds outputs");
    }
    for (unsigned i = 0; i < 4; ++i) {
        uint64_t value = ampr_u64(i ? RL_AMM_END : RL_AMM_START);
        if (!rl_orbis_write(k->a[i], &value, sizeof value))
            rl_orbis_stop_import_args(k->a, "orbis-ampr", name, "AMM bounds publication failed");
    }
    static atomic_bool logged;
    if (!atomic_exchange(&logged, true))
        rl_log(RL_LOG_WARN, "orbis-assume", "%s: LOCAL ONLY; assumed return zero, 512 GiB VA, empty MultiMap", name);
    return 0;
}


uint64_t h_sceAmprAmmCommandBufferConstructor(rl_orbis_call *k)
{
    const char *name = "sceAmprAmmCommandBufferConstructor";
    const uint64_t obj = k->a[0];
    const ampr_object zero = {0};
    ampr_object prefix = {0};
    const bool strict = apr_strict;
    if (!rl_orbis_ps5_space() || !rl_orbis_local_control(name))
        rl_orbis_stop_import_args(k->a, "orbis-ampr", name, "unverified AMM constructor");
    if (!obj || (obj & 15) || !rl_orbis_guest_accessible(obj, sizeof prefix, RL_VM_RW) ||
        (!strict && !rl_orbis_read(obj, &prefix, sizeof prefix)))
        rl_orbis_stop_import_args(k->a, "orbis-ampr", name, "invalid AMM prefix storage or alignment");
    if (strict ? !apr_construct(obj, 0, sizeof zero, true) :
        (memcmp(&prefix, &zero, sizeof prefix) || !apr_local_forget(obj, false)))
        rl_orbis_stop_import_args(k->a, "orbis-ampr", name, "nonzero AMM prefix");
    if (!strict && !rl_orbis_write(obj, &zero, sizeof zero))
        rl_orbis_stop_import_args(k->a, "orbis-ampr", name, "AMM prefix write failed");
    static atomic_bool logged;
    if (!atomic_exchange(&logged, true))
        rl_log(RL_LOG_WARN, "orbis-assume", "%s: LOCAL ONLY; assumed AMM prefix 24 bytes, preserve RAX, ignore args 2-6, no event registration", name);
    return k->c->r[RL_X64_RAX];
}


uint64_t h_sceAmprCommandBufferConstructor(rl_orbis_call *k)
{
    const ampr_object zero = {0};
    const uint64_t obj = k->a[0];
    if (apr_strict) {
        if (!apr_construct(obj, 0, sizeof zero, false))
            apr_stop("sceAmprCommandBufferConstructor", "invalid or busy command storage");
        return k->c->r[RL_X64_RAX];
    }
    if (!apr_local_forget(obj, false))
        rl_orbis_stop_import_args(k->a, "orbis-ampr", "sceAmprCommandBufferConstructor", "local command list is pending");
    if (!obj || !rl_orbis_guest_accessible(obj, sizeof zero, RL_VM_W) || !rl_orbis_write(obj, &zero, sizeof zero))
        rl_orbis_stop_import_args(k->a, "orbis-ampr", "sceAmprCommandBufferConstructor", "invalid object address");
    apr_forget(obj);
    return k->c->r[RL_X64_RAX];
}

static const char *ampr_set(const rl_orbis_call *k, bool strict, uint64_t *rc)
{
    ampr_object state;
    const uint64_t obj = k->a[0], buf = k->a[1];
    const uint32_t capacity = (uint32_t)k->a[2];
    if (!obj || !rl_orbis_guest_accessible(obj, sizeof state, RL_VM_R | RL_VM_W) || !rl_orbis_read(obj, &state, sizeof state))
        return "invalid object address";
    if (!buf || (buf & 3))
        return "unsupported backing buffer address";
    if (capacity && overlap(obj, sizeof state, buf, capacity))
        return "backing buffer overlaps the object";
    if (capacity && !rl_orbis_guest_accessible(buf, capacity, RL_VM_W))
        return "backing buffer is not writable";
    apr_packed_owner *o = strict ? apr_owner(obj) : NULL;
    if (strict && (apr_local_resetting || apr_busy(o) || apr_storage_busy(obj, buf, capacity)))
        return "busy or overlapping packed storage";
    if (strict && apr_local_find(obj) && !state.buffer)
        return "changed tracked buffer";
    if (strict && !o && !(o = apr_available_owner(obj, buf, capacity)))
        return "packed owner table full";
    if (state.buffer || state.used || state.count || state.capacity) {
        const uint64_t old = ampr_u64(state.buffer);
        apr_chain previous;
        ampr_object list;
        const bool tracked = strict ? apr_local_find(obj) != NULL : apr_local_tracked(obj);
        if (!tracked && old == buf && ampr_u32(state.capacity) == capacity &&
            (apr_pair(obj, state, &previous) || apr_list_state(obj, &list))) {
            if (strict) {
                if (o->object != obj || !o->list || apr_packed_match(o, state))
                    return "unrecorded packed shortcut";
                o->shortcut = true;
            }
            return NULL;
        }
        if (old && capacity == 0x10 && ampr_u32(state.capacity) == 0x1000 && !state.used && !state.count &&
            !(old & 3) && !overlap(obj, sizeof state, old, 0x1000) && rl_orbis_guest_accessible(old, 0x1000, RL_VM_W)) {
            *rc = AMPR_EBUSY;
            return NULL;
        }
        const char *api = "sceAmprCommandBufferSetBuffer";
        if (tracked) {
            if (capacity == 0x401) {
                *rc = AMPR_EINVAL;
                return NULL;
            }
            if (!apr_local_enabled(api) || !capacity || (capacity & 3) || capacity > (64u << 20) ||
                !apr_local_rebind(obj, buf, capacity, strict))
                return "unsupported tracked buffer replacement";
            if (strict)
                apr_attach(o, obj, buf, capacity);
            return NULL;
        } else {
            uint32_t tag;
            if (state.used || state.count || state.unknown || !apr_lists() || !apr_capacity(ampr_u32(state.capacity), 20) ||
                !apr_range(old, sizeof tag, RL_VM_R) || !rl_orbis_read(old, &tag, sizeof tag) ||
                (ampr_u32(tag) & 0xffff0000u) != APR_LIST_TAG || !apr_capacity(capacity, 20) ||
                overlap(obj, 40, buf, capacity) || !apr_range(buf, capacity, RL_VM_RW))
                return "unsupported buffer replacement";
        }
    }
    if (capacity == 0x401) {
        *rc = AMPR_EINVAL;
        return NULL;
    }
    if ((capacity < 0x20 || capacity > 0x1000 || (capacity & (capacity - 1))) &&
        (!capacity || (capacity & 3) || capacity > (64u << 20) || (obj & 7) || state.unknown ||
         !apr_local_enabled("sceAmprCommandBufferSetBuffer")))
        return "unsupported capacity";
    state.capacity = ampr_u32(capacity);
    state.buffer = ampr_u64(buf);
    const size_t offset = offsetof(ampr_object, capacity);
    if (!rl_orbis_write(obj + offset, &state.capacity, sizeof state - offset))
        return "could not store backing buffer in the object";
    if (strict)
        apr_attach(o, obj, buf, capacity);
    return NULL;
}

/** @brief Configures the guest command buffer from the first three registers.
 * The local forwarding call census did not establish RCX, R8 or R9; treating
 * their incoming contents as options would reject otherwise valid calls.
 */
uint64_t h_sceAmprCommandBufferSetBuffer(rl_orbis_call *k)
{
    const bool strict = apr_strict;
    if (strict)
        pthread_mutex_lock(&apr_local_lock);
    uint64_t rc = 0;
    const char *error = ampr_set(k, strict, &rc);
    if (strict)
        pthread_mutex_unlock(&apr_local_lock);
    if (error)
        set_stop(k, error);
    return rc;
}

static bool apr_private_cursor(uint64_t obj, uint32_t used)
{
    pthread_mutex_lock(&apr_mutex);
    const bool bound = apr_find(obj) != NULL;
    pthread_mutex_unlock(&apr_mutex);
    if (bound)
        return true;
    if (used != sizeof(apr_read_record) && used != sizeof(apr_chain))
        return false;
    ampr_object state;
    if (!apr_range(obj, sizeof state, RL_VM_R) || !rl_orbis_read(obj, &state, sizeof state))
        return false;
    const uint64_t buf = ampr_u64(state.buffer);
    const uint32_t cap = ampr_u32(state.capacity);
    uint32_t tag;
    return cap == 0x100 && ampr_u32(state.count) == (used == sizeof(apr_chain) ? 2u : 1u) &&
           !(buf & 3) && !overlap(obj, 40, buf, cap) && apr_range(buf, used, RL_VM_R) &&
           rl_orbis_read(buf, &tag, sizeof tag) && ampr_u32(tag) == APR_READ_TAG;
}

uint64_t h_sceAmprCommandBufferGetCurrentOffset(rl_orbis_call *k)
{
    uint32_t used;
    const uint64_t obj = k->a[0];
    const size_t offset = offsetof(ampr_object, used);
    if (!obj || !rl_orbis_guest_accessible(obj, offset + sizeof used, RL_VM_R) ||
        !rl_orbis_read(obj + offset, &used, sizeof used))
        rl_orbis_stop_import_args(k->a, "orbis-ampr", "sceAmprCommandBufferGetCurrentOffset", "invalid object address");
    used = ampr_u32(used);
    if (apr_private_cursor(obj, used))
        apr_stop("sceAmprCommandBufferGetCurrentOffset", "native APR cursor is not established");
    return used;
}

/** @brief Encodes the observed inline and wide-immediate records only. */
uint64_t h_sceAmprCommandBufferWriteAddress_04_00(rl_orbis_call *k)
{
    const uint64_t obj = k->a[0], addr = k->a[1];
    if (apr_local_tracked(obj)) {
        if (k->a[3] || (addr & 7) || addr >= APR_LOCAL_CPU_END || !apr_range(addr, 8, RL_VM_RW))
            write_stop(k, "unsupported local write shape");
        const apr_local_step step = { .kind = APR_SIGNAL, .addr = addr, .value = k->a[2] };
        return apr_local_append("sceAmprCommandBufferWriteAddress_04_00", obj, step, 24);
    }
    ampr_object list;
    if (apr_signal_state(obj, &list, true))
        return apr_signal("sceAmprCommandBufferWriteAddress_04_00", k, list, false);
    const uint32_t value = (uint32_t)k->a[2];
    if (value == 4 && (uint32_t)k->a[3] == 0 && apr_append_completion(obj, addr))
        return 0;
    if ((uint32_t)k->a[3])
        write_stop(k, "unsupported write mode");
    if (!addr || (addr & 3) || addr >> 48 || !rl_orbis_guest_accessible(addr, 8, RL_VM_W))
        write_stop(k, "unsupported target address");
    const bool inlined = value <= 3;
    if (!inlined && (value < UINT32_C(0x10000000) || value >= UINT32_C(0xf0000000)))
        write_stop(k, "unsupported immediate encoding");

    ampr_object state;
    if (!obj || !rl_orbis_guest_accessible(obj, sizeof state, RL_VM_R | RL_VM_W) || !rl_orbis_read(obj, &state, sizeof state))
        write_stop(k, "invalid object address");
    const uint64_t buf = ampr_u64(state.buffer);
    const uint32_t capacity = ampr_u32(state.capacity);
    const uint32_t used = ampr_u32(state.used), count = ampr_u32(state.count);
    const uint32_t bytes = inlined ? 8 : 12;
    if (!buf || !capacity)
        write_stop(k, "command buffer is not configured");
    if ((buf & 3) || (used & 3) || (capacity & 3) || used > capacity || used > UINT64_MAX - buf)
        write_stop(k, "invalid command buffer state");
    if (count == UINT32_MAX)
        write_stop(k, "command count would overflow");
    if (overlap(obj, sizeof state, buf, capacity))
        write_stop(k, "command bytes overlap the object");
    if (!rl_orbis_guest_accessible(buf, capacity, RL_VM_W))
        write_stop(k, "command bytes are not writable");
    if (addr & 4)
        return AMPR_EINVAL;
    if (overlap(addr, 8, obj, sizeof state) || overlap(addr, 8, buf, capacity))
        apr_field("sceAmprCommandBufferWriteAddress_04_00", count, "write overlap");
    if (used || count) {
        const char *api = "sceAmprCommandBufferWriteAddress_04_00";
        uint32_t tag;
        if (!used || !count || count > used / 8 || (capacity > 0x1000 && !apr_local_enabled(api)) ||
            !apr_range(buf, used, RL_VM_R) || !rl_orbis_read(buf, &tag, 4))
            apr_field(api, 0, "write cursor");
        if (used > 0x1000 && capacity > (64u << 20))
            rl_orbis_stop("orbis-apr", "%s: used=%u capacity=%u count=%u", api, used, capacity, count);
        uint32_t prefix = 0;
        if (ampr_u32(tag) == APR_READ_TAG) {
            const uint32_t read_bytes = apr_read_bytes(capacity);
            apr_read_record read = {0};
            if (!rl_orbis_local_control("sceKernelAprSubmitCommandBuffer") || !apr_capacity(capacity, read_bytes) ||
                !apr_range(obj, 40, RL_VM_RW) || overlap(obj, 40, buf, capacity) || used < read_bytes ||
                !rl_orbis_read(buf, &read, read_bytes))
                apr_field(api, count, "write shape");
            pthread_mutex_lock(&apr_mutex);
            const apr_binding *slot = apr_find(obj);
            const bool bound = slot && slot->buffer == buf && slot->used == read_bytes &&
                               !memcmp(&slot->bytes.read, &read, read_bytes);
            pthread_mutex_unlock(&apr_mutex);
            if (!bound || overlap(addr, 8, ampr_u64(read.dst), ampr_u64(read.len)) || overlap(addr, 8, obj, 40))
                apr_field(api, count, "compact read binding or overlap");
            prefix = read_bytes;
        }
        apr_decode_writes(api, buf + prefix, used - prefix, count - (prefix != 0));
        if (used - prefix > 0x1000) {
            static atomic_bool logged;
            apr_local_warn(api, &logged, "inferred compact write list longer than 4096 bytes");
        }
    }
    if (capacity - used < bytes)
        return AMPR_EBUSY;

    const uint32_t opcode = inlined ? 0x0105u : 0x4205u;
    const uint32_t packet[] = {
        ampr_u32(opcode | (value & 3u) << 12 | (uint32_t)(addr >> 32) << 16),
        ampr_u32((uint32_t)addr), ampr_u32(value >> 2),
    };
    if (!rl_orbis_write(buf + used, packet, bytes))
        write_stop(k, "could not append command bytes");
    const uint32_t cursor[] = { ampr_u32(used + bytes), ampr_u32(count + 1) };
    if (!rl_orbis_write(obj + offsetof(ampr_object, used), cursor, sizeof cursor))
        write_stop(k, "could not commit the command cursor");
    return 0;
}

static bool amm_span(uint64_t addr, uint64_t len)
{
    return addr >= RL_AMM_START && addr < RL_AMM_END && len && len <= RL_AMM_END - addr &&
           !((addr | len) & (RL_ORBIS_PAGE - 1));
}

static bool amm_pa_shape(uint32_t type, uint32_t prot)
{
    return type == RL_ORBIS_DIRECT_CACHED_SHARED && !(prot & ~0xf3u);
}

static uint64_t amm_map_command(rl_orbis_call *k, apr_local_kind kind)
{
    const char *api = apr_local_commands[kind];
    const uint64_t addr = k->a[1], len = k->a[2];
    const uint32_t type = kind == AMM_UNMAP ? RL_PRT_UNMAP : kind == AMM_ALLOCATE ? (uint32_t)k->a[3] : 0;
    const uint32_t prot = kind == AMM_ALLOCATE ? (uint32_t)k->a[4] : 0;
    if (!amm_enabled(api) || !amm_span(addr, len) || (kind == AMM_ALLOCATE && !amm_pa_shape(type, prot)))
        rl_orbis_stop_import_args(k->a, "orbis-ampr", api, "unverified AMM map command");
    const apr_local_step step = { .kind = kind, .addr = addr, .value = len, .index = type, .mask = prot };
    return apr_local_append(api, k->a[0], step, kind == AMM_ALLOCATE ? 40 : kind == AMM_MAP ? 24 : 12);
}

uint64_t h_sceAmprAmmCommandBufferMapAsPrt(rl_orbis_call *k) { return amm_map_command(k, AMM_MAP); }
uint64_t h_sceAmprAmmCommandBufferAllocatePaForPrt(rl_orbis_call *k) { return amm_map_command(k, AMM_ALLOCATE); }
uint64_t h_sceAmprAmmCommandBufferUnmapToPrt(rl_orbis_call *k) { return amm_map_command(k, AMM_UNMAP); }

static uint64_t amm_measure(rl_orbis_call *k, const char *api, bool alloc)
{
    if (!amm_enabled(api) || !amm_span(k->a[0], k->a[1]) || (alloc && !amm_pa_shape((uint32_t)k->a[2], (uint32_t)k->a[3])))
        rl_orbis_stop_import_args(k->a, "orbis-ampr", api, "unverified AMM measure command");
    return alloc ? 40 : 24;
}

uint64_t h_sceAmprAmmMeasureAmmCommandSizeMapAsPrt(rl_orbis_call *k)
{
    return amm_measure(k, "sceAmprAmmMeasureAmmCommandSizeMapAsPrt", false);
}

uint64_t h_sceAmprAmmMeasureAmmCommandSizeAllocatePaForPrt(rl_orbis_call *k)
{
    return amm_measure(k, "sceAmprAmmMeasureAmmCommandSizeAllocatePaForPrt", true);
}

uint64_t h_sceAmprAmmCommandBufferDestructor(rl_orbis_call *k)
{
    const char *api = "sceAmprAmmCommandBufferDestructor";
    const uint64_t obj = k->a[0];
    ampr_object state;
    pthread_mutex_lock(&apr_local_lock);
    if (!amm_enabled(api) || !apr_local_state(obj, sizeof state, &state)) {
        pthread_mutex_unlock(&apr_local_lock);
        rl_orbis_stop_import_args(k->a, "orbis-ampr", api, "unverified AMM object");
    }
    apr_local_list *p = apr_local_find(obj);
    apr_packed_owner *o = apr_strict ? apr_owner(obj) : NULL;
    const bool ok = p ? !p->pending && apr_local_matches(p) :
                    o ? !apr_busy(o) && !apr_packed_match(o, state) : !state.used && !state.count;
    if (ok) {
        if (p)
            p->object = 0;
        apr_drop(o);
    }
    pthread_mutex_unlock(&apr_local_lock);
    if (!ok)
        rl_orbis_stop_import_args(k->a, "orbis-ampr", api, "AMM object is busy or changed");
    return 0;
}

uint64_t h_sceAmprAmmSubmitCommandBuffer(rl_orbis_call *k)
{
    static atomic_bool logged;
    return amm_submit(k, "sceAmprAmmSubmitCommandBuffer", 0, 0, &logged);
}

uint64_t h_sceAmprAmmSubmitCommandBuffer2(rl_orbis_call *k)
{
    static atomic_bool logged;
    return amm_submit(k, "sceAmprAmmSubmitCommandBuffer2", k->a[3], k->a[4], &logged);
}

uint64_t h_sceAmprAmmSubmitCommandBuffer3(rl_orbis_call *k)
{
    static atomic_bool logged;
    return amm_submit(k, "sceAmprAmmSubmitCommandBuffer3", 0, k->a[3], &logged);
}

static uint64_t ampr_local_command(rl_orbis_call *k, apr_local_kind kind)
{
    const char *api = apr_local_commands[kind];
    const uint64_t addr = k->a[1], value = k->a[2];
    if (kind == APR_COMPLETE && apr_local_enabled(api)) {
        ampr_object list;
        if (!apr_local_tracked(k->a[0]) && apr_signal_state(k->a[0], &list, false))
            return apr_signal(api, k, list, true);
    }
    if (!amm_enabled(api))
        rl_orbis_stop_import_args(k->a, "orbis-ampr", api, "unverified command or opt-in disabled");
    apr_local_step step = { .kind = kind, .addr = addr, .value = value };
    uint32_t bytes = 24;
    if (apr_local_output_kind(kind)) {
        if (kind == APR_COPY_COUNTER && k->a[3])
            rl_orbis_stop("orbis-ampr", "%s: unsupported output command: counter=%u mode=%llu", api,
                          (unsigned)(uint8_t)value, (unsigned long long)k->a[3]);
        if (!addr || (addr & 7) || addr >= RL_AMM_START || !apr_range(addr, 8, RL_VM_W) || (kind == APR_TIME && value))
            rl_orbis_stop_import_args(k->a, "orbis-ampr", api, "unsupported output command");
        if (kind == APR_COPY_COUNTER)
            step.index = (uint8_t)value;
    } else if (kind == APR_NOP) {
        if (!(uint32_t)addr || (uint32_t)addr > 16)
            rl_orbis_stop_import_args(k->a, "orbis-ampr", api, "unsupported no-op size");
        bytes = (uint32_t)addr * 4;
    } else if (kind == APR_MARK_POP) {
        bytes = 8;
    } else {
        bytes = 0;
        for (unsigned i = 0; i < 56; ++i) {
            uint8_t ch;
            if (!addr || addr > UINT64_MAX - i || !apr_range(addr + i, 1, RL_VM_R) || !rl_orbis_read(addr + i, &ch, 1))
                break;
            if (!ch) {
                bytes = 8 + ((i + 8) & ~7u);
                break;
            }
        }
        if (!bytes)
            rl_orbis_stop_import_args(k->a, "orbis-ampr", api, "unsupported marker storage");
        step.addr = step.value = 0;
    }
    return apr_local_append(api, k->a[0], step, bytes);
}

uint64_t h_sceAmprCommandBufferWriteAddressOnCompletion(rl_orbis_call *k) { return ampr_local_command(k, APR_COMPLETE); }
uint64_t h_sceAmprCommandBufferWriteAddressFromCounter_04_00(rl_orbis_call *k) { return ampr_local_command(k, APR_COPY_COUNTER); }
uint64_t h_sceAmprCommandBufferWriteAddressFromTimeCounter_04_00(rl_orbis_call *k) { return ampr_local_command(k, APR_TIME); }
uint64_t h_sceAmprCommandBufferWriteAddressFromTimeCounterOnCompletion(rl_orbis_call *k) { return ampr_local_command(k, APR_TIME_COMPLETE); }
uint64_t h_sceAmprCommandBufferNop(rl_orbis_call *k) { return ampr_local_command(k, APR_NOP); }
uint64_t h_sceAmprCommandBufferSetMarker(rl_orbis_call *k) { return ampr_local_command(k, APR_MARK_SET); }
uint64_t h_sceAmprCommandBufferPushMarker(rl_orbis_call *k) { return ampr_local_command(k, APR_MARK_PUSH); }
uint64_t h_sceAmprCommandBufferPopMarker(rl_orbis_call *k) { return ampr_local_command(k, APR_MARK_POP); }

void rl_orbis_prt_reset(void)
{
    pthread_mutex_lock(&apr_local_lock);
    apr_local_reset_locked();
    pthread_mutex_unlock(&apr_local_lock);
}

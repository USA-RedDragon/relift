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
    for (unsigned i = 0; i < 6; ++i)
        if (k->a[i])
            rl_orbis_stop_import_args(k->a, "orbis-ampr", "sceAmprAmmGiveDirectMemory", "unverified direct-memory donation");
    return AMPR_EINVAL;
}

uint64_t h_sceAmprCommandBufferConstructor(rl_orbis_call *k)
{
    const ampr_object zero = {0};
    const uint64_t obj = k->a[0];
    if (!apr_local_forget(obj, false))
        rl_orbis_stop_import_args(k->a, "orbis-ampr", "sceAmprCommandBufferConstructor", "local command list is pending");
    if (!obj || !rl_orbis_guest_accessible(obj, sizeof zero, RL_VM_W) || !rl_orbis_write(obj, &zero, sizeof zero))
        rl_orbis_stop_import_args(k->a, "orbis-ampr", "sceAmprCommandBufferConstructor", "invalid object address");
    apr_forget(obj);
    return k->c->r[RL_X64_RAX];
}

/** @brief Configures the guest command buffer from the first three registers.
 * The local forwarding call census did not establish RCX, R8 or R9; treating
 * their incoming contents as options would reject otherwise valid calls.
 */
uint64_t h_sceAmprCommandBufferSetBuffer(rl_orbis_call *k)
{
    ampr_object state;
    const uint64_t obj = k->a[0], buf = k->a[1];
    const uint32_t capacity = (uint32_t)k->a[2];
    if (!obj || !rl_orbis_guest_accessible(obj, sizeof state, RL_VM_R | RL_VM_W) || !rl_orbis_read(obj, &state, sizeof state))
        set_stop(k, "invalid object address");
    if (!buf || (buf & 3))
        set_stop(k, "unsupported backing buffer address");
    if (capacity && overlap(obj, sizeof state, buf, capacity))
        set_stop(k, "backing buffer overlaps the object");
    if (capacity && !rl_orbis_guest_accessible(buf, capacity, RL_VM_W))
        set_stop(k, "backing buffer is not writable");
    if (state.buffer || state.used || state.count || state.capacity) {
        const uint64_t old = ampr_u64(state.buffer);
        apr_chain previous;
        if (old == buf && capacity == 0x100 && ampr_u32(state.capacity) == capacity && apr_pair(obj, state, &previous))
            return 0;
        if (old && capacity == 0x10 && ampr_u32(state.capacity) == 0x1000 && !state.used && !state.count &&
            !(old & 3) && !overlap(obj, sizeof state, old, 0x1000) && rl_orbis_guest_accessible(old, 0x1000, RL_VM_W))
            return AMPR_EBUSY;
        set_stop(k, "unsupported buffer replacement");
    }
    if (capacity == 0x401)
        return AMPR_EINVAL;
    if (capacity < 0x20 || capacity > 0x1000 || (capacity & (capacity - 1)))
        set_stop(k, "unsupported capacity");
    state.capacity = ampr_u32(capacity);
    state.buffer = ampr_u64(buf);
    const size_t offset = offsetof(ampr_object, capacity);
    if (!rl_orbis_write(obj + offset, &state.capacity, sizeof state - offset))
        set_stop(k, "could not store backing buffer in the object");
    return 0;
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
        uint32_t words[0x1000 / 4];
        if (!used || !count || count > used / 8 || capacity > sizeof words || !apr_range(buf, used, RL_VM_R) ||
            !rl_orbis_read(buf, words, used))
            apr_field(api, 0, "write cursor");
        if (ampr_u32(words[0]) == APR_READ_TAG)
            apr_field(api, count, "write shape");
        apr_decode_writes(api, words, used, count);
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

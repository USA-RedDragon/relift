#include "fast_write_guard.h"

#define APR_READ_TAG UINT32_C(0x524c4101)
#define APR_DONE_TAG UINT64_C(0x524c4102)

typedef struct apr_read_record {
    uint32_t tag, id;
    uint64_t dst, len, offset, generation;
} apr_read_record;

typedef struct apr_chain {
    apr_read_record read;
    uint64_t done_tag, done;
} apr_chain;

_Static_assert(sizeof(apr_read_record) == 40 && sizeof(apr_chain) == 56, "APR private record size");

static bool apr_range(uint64_t addr, uint64_t bytes, uint32_t perm)
{
    return addr && bytes && bytes <= SIZE_MAX && addr <= UINT64_MAX - bytes &&
           rl_orbis_guest_accessible(addr, (size_t)bytes, perm);
}

static _Noreturn void apr_stop(const char *api, const char *why)
{
    rl_orbis_stop("orbis-apr", "%s: %s", api, why);
}

#include "apr_counter.inc"

static bool apr_capacity(uint32_t cap, size_t need)
{
    if (cap == 0x100)
        return true;
    if (!cap || cap < need || (cap & 3) || cap > (64u << 20) || !rl_orbis_local_control("AprReadCapacity"))
        return false;
    static atomic_bool logged;
    apr_local_warn("AprReadCapacity", &logged, "assumed word-aligned APR buffer capacity");
    return true;
}

static uint32_t apr_read_bytes(uint32_t cap)
{
    return cap == 0x100 ? sizeof(apr_read_record) : offsetof(apr_read_record, generation);
}

#include "apr_list.inc"

typedef struct apr_binding {
    uint64_t object, buffer;
    apr_chain bytes;
    uint32_t used;
} apr_binding;

static pthread_mutex_t apr_mutex = PTHREAD_MUTEX_INITIALIZER;
static apr_binding *apr_bindings;
static size_t apr_count, apr_binding_capacity;
static uint64_t apr_generation;

static apr_binding *apr_find(uint64_t obj)
{
    for (size_t i = 0; i < apr_count; ++i)
        if (apr_bindings[i].object == obj)
            return &apr_bindings[i];
    return NULL;
}

static apr_binding *apr_reserve(void)
{
    if (apr_count == apr_binding_capacity) {
        if (apr_binding_capacity > SIZE_MAX / sizeof *apr_bindings / 2)
            return NULL;
        const size_t capacity = apr_binding_capacity ? 2 * apr_binding_capacity : 16;
        apr_binding *grown = realloc(apr_bindings, capacity * sizeof *grown);
        if (!grown)
            return NULL;
        apr_bindings = grown;
        apr_binding_capacity = capacity;
    }
    return &apr_bindings[apr_count];
}

static void apr_forget(uint64_t obj)
{
    pthread_mutex_lock(&apr_mutex);
    apr_binding *slot = apr_find(obj);
    if (slot)
        *slot = apr_bindings[--apr_count];
    pthread_mutex_unlock(&apr_mutex);
}

void rl_orbis_sce_fs_mount(const char *app0)
{
    pthread_mutex_lock(&apr_local_lock);
    apr_local_reset_locked();
    pthread_mutex_lock(&apr_mutex);
    free(apr_bindings);
    apr_bindings = NULL;
    apr_count = apr_binding_capacity = 0;
    pthread_mutex_unlock(&apr_mutex);
    rl_orbis_apr_mount_files(app0);
    apr_strict = apr_local_enabled("AprPackedWait");
    if (apr_strict) {
        static atomic_bool logged;
        apr_local_warn("AprPackedWait", &logged, "one-shot recorded packed reads before a counter wait");
    }
    pthread_mutex_unlock(&apr_local_lock);
}

static _Noreturn void apr_field(const char *api, unsigned index, const char *field)
{
    rl_orbis_stop("orbis-apr", "%s: command %u: %s", api, index, field);
}

static void apr_commit(const char *api, uint64_t obj, uint64_t buf, uint32_t cap, apr_chain *chain, bool completion)
{
    const uint32_t read_bytes = apr_read_bytes(cap);
    const uint32_t old = completion ? read_bytes : 0;
    const uint32_t used = read_bytes + (completion ? sizeof chain->done_tag + sizeof chain->done : 0);
    const uint32_t cursor[] = { ampr_u32(used), ampr_u32(completion ? 2 : 1) };
    uint8_t before[sizeof *chain], wire[sizeof *chain];
    pthread_mutex_lock(&apr_mutex);
    apr_binding *slot = apr_find(obj);
    const char *error = NULL;
    if (completion) {
        if (!slot || slot->buffer != buf || slot->used != old || memcmp(&slot->bytes, chain, old))
            error = "read binding";
    } else if (slot || apr_generation == UINT64_MAX || !(slot = apr_reserve())) {
        error = "read binding unavailable";
    } else {
        chain->read.generation = ampr_u64(++apr_generation);
    }
    if (!error) {
        memcpy(wire, &chain->read, read_bytes);
        if (completion)
            memcpy(wire + read_bytes, &chain->done_tag, used - read_bytes);
        if (!rl_orbis_read(buf + old, before, used - old) ||
            !rl_orbis_write(buf + old, wire + old, used - old))
            error = "command bytes";
        else if (!rl_orbis_write(obj + offsetof(ampr_object, used), cursor, sizeof cursor))
            error = rl_orbis_write(buf + old, before, used - old) ? "cursor" : "cursor rollback";
        else {
            *slot = (apr_binding){ obj, buf, *chain, used };
            if (!completion)
                ++apr_count;
        }
    }
    pthread_mutex_unlock(&apr_mutex);
    if (error)
        apr_field(api, completion, error);
}

static void apr_decode_writes(const char *api, uint64_t buf, uint32_t used, uint32_t count)
{
    uint32_t words[0x1000 / 4], pos = 0, start = 0, end = 0;
    for (uint32_t i = 0; i < count; ++i) {
        if (used - pos < 8)
            apr_field(api, i, "write length");
        if (end - pos < 12) {
            start = pos;
            end = used - pos > sizeof words ? pos + sizeof words : used;
            if (!rl_orbis_read(buf + start, words, end - start))
                apr_field(api, i, "buffer storage");
        }
        const uint32_t *record = words + (pos - start) / 4;
        const uint32_t tag = ampr_u32(record[0]), op = tag & 0xcfffu;
        const uint64_t addr = ((uint64_t)(tag >> 16) << 32) | ampr_u32(record[1]);
        if (op != 0x0105 && op != 0x4205)
            apr_field(api, i, "opcode");
        if (!addr || (addr & 7))
            apr_field(api, i, "write address");
        pos += 8;
        if (op == 0x4205) {
            if (used - pos < 4)
                apr_field(api, i, "wide length");
            uint64_t value = ((uint64_t)ampr_u32(record[2]) << 2) | ((tag >> 12) & 3);
            if (value < 0x10000000 || value >= 0xf0000000)
                apr_field(api, i, "wide value");
            pos += 4;
        }
    }
    if (pos != used)
        apr_field(api, count, "trailing bytes");
}

static apr_chain apr_decode(const char *api, uint64_t obj, ampr_object state)
{
    const uint64_t buf = ampr_u64(state.buffer);
    const uint32_t cap = ampr_u32(state.capacity), used = ampr_u32(state.used), count = ampr_u32(state.count);
    const uint32_t read_bytes = apr_read_bytes(cap);
    if (state.unknown)
        apr_field(api, 0, "object flags");
    if (!apr_capacity(cap, 0))
        apr_field(api, 0, "capacity");
    if (!used || (used & 3) || used > cap)
        apr_field(api, 0, "used");
    if (!count || count > used / 8)
        apr_field(api, 0, "count");
    uint32_t tag;
    if ((buf & 3) || overlap(obj, 40, buf, cap) || !apr_range(buf, cap, RL_VM_R) || !rl_orbis_read(buf, &tag, 4))
        apr_field(api, 0, "buffer storage");
    if (ampr_u32(tag) != APR_READ_TAG) {
        if (used > 0x1000)
            apr_field(api, 0, "buffer storage");
        apr_decode_writes(api, buf, used, count);
        apr_field(api, 0, "native write submit not established");
    }
    apr_chain chain = {0};
    if (count != 2)
        apr_field(api, count < 2 ? count : 2, "count");
    if (used != read_bytes + sizeof chain.done_tag + sizeof chain.done)
        apr_field(api, used < read_bytes ? 0 : 1, "record length");
    if (!rl_orbis_read(buf, &chain.read, read_bytes) ||
        !rl_orbis_read(buf + read_bytes, &chain.done_tag, used - read_bytes))
        apr_field(api, 0, "buffer storage");
    if (ampr_u64(chain.done_tag) != APR_DONE_TAG)
        apr_field(api, 1, "completion tag");
    if (!rl_orbis_apr_file_known(ampr_u32(chain.read.id)))
        apr_field(api, 0, "file ID");
    const uint64_t dst = ampr_u64(chain.read.dst), len = ampr_u64(chain.read.len), offset = ampr_u64(chain.read.offset);
    const uint64_t done = ampr_u64(chain.done);
    if (!len || offset > INT64_MAX || len > INT64_MAX - offset)
        apr_field(api, 0, "file range");
    if (!apr_range(dst, len, RL_VM_W) || overlap(dst, len, obj, 40) || overlap(dst, len, buf, cap))
        apr_field(api, 0, "read destination");
    if ((done & 7) || !apr_range(done, 8, RL_VM_R | RL_VM_W))
        apr_field(api, 1, "completion storage");
    if (overlap(done, 8, dst, len) || overlap(done, 8, buf, cap) || overlap(done, 8, obj, 40))
        apr_field(api, 1, "completion overlap");
    pthread_mutex_lock(&apr_mutex);
    const apr_binding *slot = apr_find(obj);
    const char *error = NULL;
    if (slot && cap != 0x100)
        chain.read.generation = slot->bytes.read.generation;
    if (!slot || slot->bytes.read.generation != chain.read.generation)
        error = "generation";
    else if (slot->buffer != buf)
        error = "buffer binding";
    else if (slot->used != used || memcmp(&slot->bytes, &chain, sizeof chain))
        error = "record binding";
    pthread_mutex_unlock(&apr_mutex);
    if (error)
        apr_field(api, 0, error);
    return chain;
}

static bool apr_pair(uint64_t obj, ampr_object state, apr_chain *out)
{
    const uint64_t buf = ampr_u64(state.buffer);
    const uint32_t cap = ampr_u32(state.capacity);
    const uint32_t read_bytes = apr_read_bytes(cap), used = read_bytes + sizeof out->done_tag + sizeof out->done;
    *out = (apr_chain){0};
    return ampr_u32(state.count) == 2 && ampr_u32(state.used) == used && apr_capacity(cap, used) &&
           !(buf & 3) && !overlap(obj, 40, buf, cap) && apr_range(buf, cap, RL_VM_R) &&
           rl_orbis_read(buf, &out->read, read_bytes) && rl_orbis_read(buf + read_bytes, &out->done_tag, used - read_bytes) &&
           ampr_u32(out->read.tag) == APR_READ_TAG && ampr_u64(out->done_tag) == APR_DONE_TAG;
}

static bool apr_construct(uint64_t obj, size_t offset, size_t size, bool require_zero)
{
    const ampr_object zero = {0};
    ampr_object prefix;
    pthread_mutex_lock(&apr_local_lock);
    apr_packed_owner *o = obj ? apr_owner(obj) : NULL;
    apr_local_list *p = obj ? apr_local_find(obj) : NULL;
    const bool ok = obj && !apr_local_resetting && !apr_busy(o) && (!p || !p->pending) &&
                    !apr_peer(obj, obj + offset, size) && apr_range(obj + offset, size, RL_VM_W) &&
                    (!require_zero || (rl_orbis_read(obj, &prefix, sizeof prefix) && !memcmp(&prefix, &zero, sizeof zero))) &&
                    rl_orbis_write(obj + offset, &zero, size);
    if (ok) {
        apr_peers(obj, obj + offset, size, APR_RETIRE_IDLE);
        if (p)
            p->object = 0;
        apr_drop(o);
        apr_forget(obj);
    }
    pthread_mutex_unlock(&apr_local_lock);
    return ok;
}

/** @brief Exact extension writes from obSCEne FW 12.40, report-20261013-172400.log:18770-18828.
 * The caller initializes the base separately and does not consume RAX.
 */
uint64_t h_sceAmprAprCommandBufferConstructor(rl_orbis_call *k)
{
    const char *api = "sceAmprAprCommandBufferConstructor";
    const uint64_t obj = k->a[0], zero[2] = {0};
    if (!obj || obj > UINT64_MAX - 40 || k->a[1] != obj + 24 || k->a[2] != obj + 32 ||
        !apr_range(k->a[1], sizeof zero, RL_VM_W) ||
        !(apr_strict ? apr_construct(obj, 24, sizeof zero, false) : rl_orbis_write(k->a[1], zero, sizeof zero)))
        apr_stop(api, "unsupported extension storage");
    return k->c->r[RL_X64_RAX];
}

/** @brief obSCEne de5efc40 report-20261017-gt-census:2030-2053:
 * two identical wide writes, followed by successful reset and replacement
 * of just the first packet. The private APR pair uses a different capacity. */
static bool measured_reset_pair(ampr_object state, uint64_t buf)
{
    uint32_t words[6];
    if (state.unknown || ampr_u32(state.used) != sizeof words || ampr_u32(state.count) != 2 ||
        !rl_orbis_read(buf, words, sizeof words) || memcmp(words, words + 3, 12))
        return false;
    const uint32_t addr = ampr_u32(words[1]);
    return ampr_u32(words[0]) == 0x4205 && addr && !(addr & 7) && ampr_u32(words[2]) == 0x048d159e;
}

static uint64_t apr_packed_reset(const char *api, uint64_t obj)
{
    pthread_mutex_lock(&apr_local_lock);
    ampr_object s;
    const uint32_t cursor[2] = {0};
    apr_local_list *p = obj ? apr_local_find(obj) : NULL;
    apr_packed_owner *o = obj ? apr_owner(obj) : NULL;
    const char *error = NULL;
    uint64_t rc = 0;
    if (!apr_range(obj, sizeof s, RL_VM_RW) || !rl_orbis_read(obj, &s, sizeof s)) {
        error = "invalid object storage";
    } else if (!s.buffer && !s.capacity && !o && !p) {
        rc = UINT32_C(0x80020001);
    } else {
        const uint64_t buf = ampr_u64(s.buffer);
        const uint32_t cap = ampr_u32(s.capacity);
        if (!apr_local_enabled(api) || apr_local_resetting || apr_busy(o) || (p && (p->pending || !apr_local_matches(p))) ||
            !apr_local_state(obj, p && !apr_leading_read(p) ? sizeof s : 40, &s) ||
            (!p && !apr_capacity(cap, 0) && !(cap == 0x1000 && measured_reset_pair(s, buf))) ||
            apr_storage_busy(obj, buf, cap)) {
            error = "unsupported attached buffer state";
        } else if (!o && !(o = apr_available_owner(obj, buf, cap))) {
            error = "packed owner table full";
        } else if (!rl_orbis_write(obj + offsetof(ampr_object, used), cursor, sizeof cursor)) {
            error = "cannot reset packed cursor";
        } else {
            if (p)
                p->object = 0;
            apr_forget(obj);
            apr_attach(o, obj, buf, cap);
        }
    }
    pthread_mutex_unlock(&apr_local_lock);
    if (error)
        apr_stop(api, error);
    return rc;
}

/** @brief Preserve the binding on the measured wide pair and on the private
 * APR path. The detached error follows the FW 12.40 reset probe. */
uint64_t h_sceAmprCommandBufferReset(rl_orbis_call *k)
{
    const char *api = "sceAmprCommandBufferReset";
    const uint64_t obj = k->a[0];
    if (apr_strict)
        return apr_packed_reset(api, obj);
    ampr_object state;
    if (!apr_range(obj, sizeof state, RL_VM_R | RL_VM_W) || !rl_orbis_read(obj, &state, sizeof state))
        apr_stop(api, "invalid object storage");
    const uint64_t buf = ampr_u64(state.buffer);
    const uint32_t cap = ampr_u32(state.capacity);
    if (!buf && !cap)
        return UINT32_C(0x80020001);
    if (apr_local_tracked(obj)) {
        if (!apr_local_enabled(api) || !apr_local_forget(obj, true))
            apr_stop(api, "unsupported attached buffer state");
        static atomic_bool logged;
        apr_local_warn(api, &logged, "assumed reset of an idle local command list");
        return 0;
    }
    const uint32_t cursor[2] = {0};
    const bool measured = cap == 0x100 || (cap == 0x1000 && measured_reset_pair(state, buf));
    if ((!measured && !apr_capacity(cap, 0)) || (buf & 3) || overlap(obj, 40, buf, cap) ||
        !apr_range(buf, cap, RL_VM_R | RL_VM_W) ||
        !rl_orbis_write(obj + offsetof(ampr_object, used), cursor, sizeof cursor))
        apr_stop(api, "unsupported attached buffer state");
    apr_forget(obj);
    return 0;
}

/** @brief Append one read as a private relift record, not a native APR packet.
 * The confirmed caller does not inspect the packet or cursor. No destination
 * bytes are written here; call_import already popped the guest return address.
 */
uint64_t h_sceAmprAprCommandBufferReadFile(rl_orbis_call *k)
{
    const char *api = "sceAmprAprCommandBufferReadFile";
    const uint64_t obj = k->a[0], dst = k->a[4], len = k->a[5], sp = k->c->r[RL_X64_RSP];
    const uint32_t id = (uint32_t)k->a[3];
    ampr_object state;
    uint64_t offset;
    bool recorded;
    if (!obj || obj > UINT64_MAX - 40 || k->a[1] != obj + 24 || k->a[2] != obj + 32 ||
        !apr_range(obj, 40, RL_VM_R | RL_VM_W) || !apr_read_state(obj, &state, &recorded))
        apr_stop(api, "invalid APR object storage");
    if (!apr_range(sp, sizeof offset, RL_VM_R) || !rl_orbis_read(sp, &offset, sizeof offset))
        apr_stop(api, "unreadable stack offset");
    offset = ampr_u64(offset);
    if (!len || offset > INT64_MAX || len > INT64_MAX - offset)
        apr_stop(api, "unsupported file range");
    if (!rl_orbis_apr_file_known(id))
        apr_stop(api, "unresolved file ID");
    if (!recorded && apr_local_tracked(obj)) {
        if (len > UINT32_MAX)
            apr_stop(api, "unsupported local read length");
        const bool original_wait_read = amm_enabled("AprWaitRead");
        const apr_local_step step = { .kind = original_wait_read ? APR_WAIT_READ : APR_READ,
                                     .addr = dst, .value = len, .offset = offset, .index = id };
        return apr_local_append(original_wait_read ? "AprWaitRead" : api, obj, step, offset > UINT32_MAX ? 24 : 20);
    }
    const uint64_t buf = ampr_u64(state.buffer);
    const uint32_t cap = ampr_u32(state.capacity);
    const bool lists = apr_lists();
    if ((recorded || apr_strict) && !lists)
        apr_stop(api, "packed builder: AprReadList disabled");
    if (lists) {
        if (len > UINT32_MAX || id > 511 || state.unknown || !apr_capacity(cap, 0) || (buf & 3) ||
            overlap(obj, 40, buf, cap) || !apr_range(buf, cap, RL_VM_RW) ||
            (!apr_strict && state.used && !apr_list_state(obj, &state)) || !apr_range(dst, len, RL_VM_W) ||
            overlap(dst, len, obj, 40) || overlap(dst, len, buf, cap))
            apr_stop(api, "invalid packed list read");
        const bool wide = offset > UINT32_MAX;
        uint32_t words[] = {APR_LIST_TAG | id | (wide ? 0x8000u : 0), (uint32_t)dst, (uint32_t)(dst >> 32),
                            (uint32_t)len, (uint32_t)offset, (uint32_t)(offset >> 32)};
        const apr_local_step step = { .kind = APR_READ, .addr = dst, .value = len, .offset = offset, .index = id };
        return apr_pack(api, obj, state, words, wide ? 24 : 20, step, recorded);
    }
    if (state.used || state.count || !apr_capacity(cap, apr_read_bytes(cap)) || (buf & 3) || overlap(obj, 40, buf, cap) ||
        !apr_range(buf, cap, RL_VM_R | RL_VM_W))
        apr_stop(api, "unsupported command buffer state or insufficient space");
    if (!apr_range(dst, len, RL_VM_W) || overlap(dst, len, obj, 40) || overlap(dst, len, buf, cap))
        apr_stop(api, "destination is not writable or overlaps command state");
    apr_chain chain = { .read = { ampr_u32(APR_READ_TAG), ampr_u32(id), ampr_u64(dst), ampr_u64(len), ampr_u64(offset), 0 } };
    apr_commit(api, obj, buf, cap, &chain, false);
    return 0;
}

static bool apr_append_completion(uint64_t obj, uint64_t dst)
{
    const char *api = "sceAmprCommandBufferWriteAddress_04_00";
    ampr_object state;
    apr_read_record read = {0};
    if (!apr_range(obj, 40, RL_VM_R | RL_VM_W) || !rl_orbis_read(obj, &state, sizeof state))
        return false;
    const uint64_t buf = ampr_u64(state.buffer);
    const uint32_t cap = ampr_u32(state.capacity), read_bytes = apr_read_bytes(cap);
    if (ampr_u32(state.used) != read_bytes || ampr_u32(state.count) != 1 ||
        !apr_capacity(cap, read_bytes + 16) || (buf & 3) || overlap(obj, 40, buf, cap) ||
        !apr_range(buf, cap, RL_VM_R | RL_VM_W) || !rl_orbis_read(buf, &read, read_bytes) ||
        ampr_u32(read.tag) != APR_READ_TAG)
        return false;
    if ((dst & 7) || !apr_range(dst, 8, RL_VM_R | RL_VM_W) || overlap(dst, 8, obj, 40) || overlap(dst, 8, buf, cap))
        apr_stop(api, "unsupported completion storage");
    if (overlap(dst, 8, ampr_u64(read.dst), ampr_u64(read.len)))
        apr_field(api, 1, "completion overlap");
    apr_chain chain = { read, ampr_u64(APR_DONE_TAG), ampr_u64(dst) };
    if (cap != 0x100) {
        pthread_mutex_lock(&apr_mutex);
        const apr_binding *slot = apr_find(obj);
        if (slot)
            chain.read.generation = slot->bytes.read.generation;
        pthread_mutex_unlock(&apr_mutex);
    }
    apr_commit(api, obj, buf, cap, &chain, true);
    return true;
}

static uint64_t apr_compact_submit(const char *api, uint64_t obj, ampr_object state)
{
    const uint64_t buf = ampr_u64(state.buffer);
    const uint32_t cap = ampr_u32(state.capacity), used = ampr_u32(state.used), count = ampr_u32(state.count);
    if (!rl_orbis_local_control(api) || state.unknown || !count || count > used / 8 || used > cap || cap > (64u << 20) ||
        ((used | cap | buf) & 3) || overlap(obj, 40, buf, cap) || !apr_range(buf, used, RL_VM_R))
        apr_stop(api, "invalid compact command list");
    apr_step *ops = calloc(count, sizeof *ops);
    if (!ops)
        apr_stop(api, "compact list allocation failed");
    uint32_t pos = 0, reads = 0;
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t words[3] = {0};
        if (used - pos < 8 || !rl_orbis_read(buf + pos, words, 8))
            goto invalid;
        uint32_t tag = ampr_u32(words[0]);
        apr_step *p = &ops[i];
        if (!i && tag == APR_READ_TAG) {
            apr_read_record read = {0};
            const uint32_t read_bytes = apr_read_bytes(cap);
            if (count < 2 || used < read_bytes || !rl_orbis_read(buf, &read, read_bytes) || read.tag != words[0])
                goto invalid;
            p->id = ampr_u32(read.id);
            p->dst = ampr_u64(read.dst);
            p->len = ampr_u64(read.len);
            p->offset = ampr_u64(read.offset);
            if (!rl_orbis_apr_file_known(p->id) || p->offset > INT64_MAX || p->len > INT64_MAX - p->offset)
                goto invalid;
            pthread_mutex_lock(&apr_mutex);
            const apr_binding *slot = apr_find(obj);
            const bool bound = slot && slot->buffer == buf && slot->used == read_bytes &&
                               !memcmp(&slot->bytes.read, &read, read_bytes);
            pthread_mutex_unlock(&apr_mutex);
            if (!bound)
                goto invalid;
            pos = read_bytes;
            reads = 1;
        } else {
            uint32_t opcode = tag & 0xcfffu;
            if (opcode != 0x0105 && opcode != 0x4205)
                goto invalid;
            p->dst = ((uint64_t)(tag >> 16) << 32) | ampr_u32(words[1]);
            p->len = 8;
            p->offset = (tag >> 12) & 3;
            pos += 8;
            if (opcode == 0x4205) {
                if (used - pos < 4 || !rl_orbis_read(buf + pos, words + 2, 4))
                    goto invalid;
                p->offset |= (uint64_t)ampr_u32(words[2]) << 2;
                if (p->offset < 0x10000000 || p->offset >= 0xf0000000)
                    goto invalid;
                pos += 4;
            }
            if ((p->dst & 7) || (reads && overlap(p->dst, 8, ops[0].dst, ops[0].len)))
                goto invalid;
        }
        if (!apr_range(p->dst, p->len, RL_VM_W) || overlap(p->dst, p->len, obj, 40) || overlap(p->dst, p->len, buf, cap))
            goto invalid;
    }
    if (pos != used)
        goto invalid;
    static atomic_bool logged;
    if (!atomic_exchange(&logged, true))
        rl_log(RL_LOG_WARN, "orbis-assume", "%s: LOCAL ONLY; synchronous compact write submission", api);
    if (reads) {
        const char *error = rl_orbis_apr_read_file(ops->id, ops->dst, ops->len, ops->offset);
        if (error) {
            free(ops);
            apr_stop(api, error);
        }
    }
    for (uint32_t i = reads; i < count; ++i) {
        uint64_t dst = ops[i].dst;
        if (!apr_range(dst, 8, RL_VM_W))
            goto invalid;
        rl_fast_writer_notice(dst, 8, "history APR compact");
        rl_cw_written(dst, 8);
        rl_stlr(rl_orbis_mem(), dst, 8, ampr_u64(ops[i].offset));
        rl_dirty_mark_vm(rl_orbis_vm(), dst, 8);
    }
    free(ops);
    return 0;
invalid:
    free(ops);
    apr_stop(api, "invalid compact command list");
}

uint64_t h_sceKernelAprSubmitCommandBuffer(rl_orbis_call *k)
{
    const char *api = "sceKernelAprSubmitCommandBuffer";
    const uint64_t obj = k->a[0];
    const uint32_t flags = (uint32_t)k->a[1];
    if (apr_local_tracked(obj)) {
        static atomic_bool logged;
        return apr_local_submit(k, api, 0, 0, &logged);
    }
    if (flags != 1)
        rl_orbis_stop("orbis-apr", "%s: unsupported submit flags %#x", api, flags);
    ampr_object list;
    if (apr_strict) {
        pthread_mutex_lock(&apr_local_lock);
        apr_packed_owner *o = obj ? apr_owner(obj) : NULL;
        if ((o && o->list) || apr_list_state(obj, &list))
            return apr_plain_locked(api, o);
        pthread_mutex_unlock(&apr_local_lock);
    } else if (apr_list_state(obj, &list)) {
        return apr_replay(api, obj, list);
    }
    ampr_object state;
    if (!apr_range(obj, 40, RL_VM_R) || !rl_orbis_read(obj, &state, sizeof state))
        apr_field(api, 0, "object storage");
    if (rl_orbis_local_control(api)) {
        apr_chain candidate;
        if (!apr_pair(obj, state, &candidate))
            return apr_compact_submit(api, obj, state);
    }
    const apr_chain chain = apr_decode(api, obj, state);
    const uint64_t dst = ampr_u64(chain.read.dst), len = ampr_u64(chain.read.len), offset = ampr_u64(chain.read.offset);
    const uint64_t done = ampr_u64(chain.done);
    const char *error = rl_orbis_apr_read_file(ampr_u32(chain.read.id), dst, len, offset);
    if (error)
        apr_stop(api, error);
    if (!apr_range(done, 8, RL_VM_R | RL_VM_W))
        apr_stop(api, "completion storage became inaccessible");
    rl_fast_writer_notice(done, 8, "history APR completion");
    rl_cw_written(done, 8);
    rl_stlr(rl_orbis_mem(), done, 8, ampr_u64(4));
    rl_dirty_mark_vm(rl_orbis_vm(), done, 8);
    return 0;
}

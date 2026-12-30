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

typedef struct apr_binding {
    uint64_t object, buffer;
    apr_chain bytes;
    uint32_t used;
} apr_binding;

static pthread_mutex_t apr_mutex = PTHREAD_MUTEX_INITIALIZER;
static apr_binding *apr_bindings;
static size_t apr_count, apr_capacity;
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
    if (apr_count == apr_capacity) {
        if (apr_capacity > SIZE_MAX / sizeof *apr_bindings / 2)
            return NULL;
        const size_t capacity = apr_capacity ? 2 * apr_capacity : 16;
        apr_binding *grown = realloc(apr_bindings, capacity * sizeof *grown);
        if (!grown)
            return NULL;
        apr_bindings = grown;
        apr_capacity = capacity;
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

void rl_orbis_apr_reset(void)
{
    apr_local_reset();
    pthread_mutex_lock(&apr_mutex);
    free(apr_bindings);
    apr_bindings = NULL;
    apr_count = apr_capacity = 0;
    pthread_mutex_unlock(&apr_mutex);
}

static _Noreturn void apr_field(const char *api, unsigned index, const char *field)
{
    rl_orbis_stop("orbis-apr", "%s: command %u: %s", api, index, field);
}

static void apr_commit(const char *api, uint64_t obj, uint64_t buf, apr_chain *chain, bool completion)
{
    const uint32_t old = completion ? sizeof chain->read : 0;
    const uint32_t used = completion ? sizeof *chain : sizeof chain->read;
    const uint32_t cursor[] = { ampr_u32(used), ampr_u32(completion ? 2 : 1) };
    uint8_t before[sizeof *chain];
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
        if (!rl_orbis_read(buf + old, before, used - old) ||
            !rl_orbis_write(buf + old, (const uint8_t *)chain + old, used - old))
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

static void apr_decode_writes(const char *api, const uint32_t *words, uint32_t used, uint32_t count)
{
    uint32_t pos = 0;
    for (uint32_t i = 0; i < count; ++i) {
        if (used - pos < 8)
            apr_field(api, i, "write length");
        const uint32_t tag = ampr_u32(words[pos / 4]), op = tag & 0xcfffu;
        const uint64_t addr = ((uint64_t)(tag >> 16) << 32) | ampr_u32(words[pos / 4 + 1]);
        if (op != 0x0105 && op != 0x4205)
            apr_field(api, i, "opcode");
        if (!addr || (addr & 7))
            apr_field(api, i, "write address");
        pos += 8;
        if (op == 0x4205) {
            if (used - pos < 4)
                apr_field(api, i, "wide length");
            uint64_t value = ((uint64_t)ampr_u32(words[pos / 4]) << 2) | ((tag >> 12) & 3);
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
    uint32_t words[0x1000 / 4];
    if (state.unknown)
        apr_field(api, 0, "object flags");
    if (!cap || cap > sizeof words || (cap & 3))
        apr_field(api, 0, "capacity");
    if (!used || (used & 3) || used > cap)
        apr_field(api, 0, "used");
    if (!count || count > used / 8)
        apr_field(api, 0, "count");
    if ((buf & 3) || overlap(obj, 40, buf, cap) || !apr_range(buf, cap, RL_VM_R) || !rl_orbis_read(buf, words, used))
        apr_field(api, 0, "buffer storage");
    if (ampr_u32(words[0]) != APR_READ_TAG) {
        apr_decode_writes(api, words, used, count);
        apr_field(api, 0, "native write submit not established");
    }
    apr_chain chain;
    if (cap != 0x100)
        apr_field(api, 0, "private capacity");
    if (count != 2)
        apr_field(api, count < 2 ? count : 2, "count");
    if (used != sizeof chain)
        apr_field(api, used < sizeof chain.read ? 0 : 1, "record length");
    memcpy(&chain, words, sizeof chain);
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
    return ampr_u32(state.count) == 2 && ampr_u32(state.used) == sizeof *out && cap == 0x100 &&
           !(buf & 3) && !overlap(obj, 40, buf, cap) && apr_range(buf, cap, RL_VM_R) &&
           rl_orbis_read(buf, out, sizeof *out) && ampr_u32(out->read.tag) == APR_READ_TAG && ampr_u64(out->done_tag) == APR_DONE_TAG;
}

/** @brief Exact extension writes from obSCEne FW 12.40, report-20261013-172400.log:18770-18828.
 * The caller initializes the base separately and does not consume RAX.
 */
uint64_t h_sceAmprAprCommandBufferConstructor(rl_orbis_call *k)
{
    const char *api = "sceAmprAprCommandBufferConstructor";
    const uint64_t obj = k->a[0], zero[2] = {0};
    if (!obj || obj > UINT64_MAX - 40 || k->a[1] != obj + 24 || k->a[2] != obj + 32 ||
        !apr_range(k->a[1], sizeof zero, RL_VM_W) || !rl_orbis_write(k->a[1], zero, sizeof zero))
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

/** @brief Preserve the binding on the measured wide pair and on the private
 * APR path. The detached error follows the FW 12.40 reset probe. */
uint64_t h_sceAmprCommandBufferReset(rl_orbis_call *k)
{
    const char *api = "sceAmprCommandBufferReset";
    const uint64_t obj = k->a[0];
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
    if ((cap != 0x100 && cap != 0x1000) || (buf & 3) || overlap(obj, 40, buf, cap) ||
        !apr_range(buf, cap, RL_VM_R | RL_VM_W) || (cap == 0x1000 && !measured_reset_pair(state, buf)) ||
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
    if (!obj || obj > UINT64_MAX - 40 || k->a[1] != obj + 24 || k->a[2] != obj + 32 ||
        !apr_range(obj, 40, RL_VM_R | RL_VM_W) || !rl_orbis_read(obj, &state, sizeof state))
        apr_stop(api, "invalid APR object storage");
    if (!apr_range(sp, sizeof offset, RL_VM_R) || !rl_orbis_read(sp, &offset, sizeof offset))
        apr_stop(api, "unreadable stack offset");
    offset = ampr_u64(offset);
    if (!len || offset > INT64_MAX || len > INT64_MAX - offset)
        apr_stop(api, "unsupported file range");
    if (!rl_orbis_apr_file_known(id))
        apr_stop(api, "unresolved file ID");
    if (apr_local_tracked(obj)) {
        if (len > UINT32_MAX)
            apr_stop(api, "unsupported local read length");
        const apr_local_step step = { .kind = APR_READ, .addr = dst, .value = len, .offset = offset, .index = id };
        return apr_local_append(api, obj, step, offset > UINT32_MAX ? 24 : 20);
    }
    const uint64_t buf = ampr_u64(state.buffer);
    const uint32_t cap = ampr_u32(state.capacity);
    if (state.used || state.count || cap != 0x100 || (buf & 3) || overlap(obj, 40, buf, cap) ||
        !apr_range(buf, cap, RL_VM_R | RL_VM_W))
        apr_stop(api, "unsupported command buffer state or insufficient space");
    if (!apr_range(dst, len, RL_VM_W) || overlap(dst, len, obj, 40) || overlap(dst, len, buf, cap))
        apr_stop(api, "destination is not writable or overlaps command state");
    apr_chain chain = { .read = { ampr_u32(APR_READ_TAG), ampr_u32(id), ampr_u64(dst), ampr_u64(len), ampr_u64(offset), 0 } };
    apr_commit(api, obj, buf, &chain, false);
    return 0;
}

static bool apr_append_completion(uint64_t obj, uint64_t dst)
{
    const char *api = "sceAmprCommandBufferWriteAddress_04_00";
    ampr_object state;
    apr_read_record read;
    if (!apr_range(obj, 40, RL_VM_R | RL_VM_W) || !rl_orbis_read(obj, &state, sizeof state) ||
        ampr_u32(state.used) != sizeof read || ampr_u32(state.count) != 1 || ampr_u32(state.capacity) != 0x100)
        return false;
    const uint64_t buf = ampr_u64(state.buffer);
    if ((buf & 3) || overlap(obj, 40, buf, 0x100) || !apr_range(buf, 0x100, RL_VM_R | RL_VM_W) ||
        !rl_orbis_read(buf, &read, sizeof read) || ampr_u32(read.tag) != APR_READ_TAG)
        return false;
    if ((dst & 7) || !apr_range(dst, 8, RL_VM_R | RL_VM_W) || overlap(dst, 8, obj, 40) || overlap(dst, 8, buf, 0x100))
        apr_stop(api, "unsupported completion storage");
    if (overlap(dst, 8, ampr_u64(read.dst), ampr_u64(read.len)))
        apr_field(api, 1, "completion overlap");
    apr_chain chain = { read, ampr_u64(APR_DONE_TAG), ampr_u64(dst) };
    apr_commit(api, obj, buf, &chain, true);
    return true;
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
    ampr_object state;
    if (!apr_range(obj, 40, RL_VM_R) || !rl_orbis_read(obj, &state, sizeof state))
        apr_field(api, 0, "object storage");
    const apr_chain chain = apr_decode(api, obj, state);
    const uint64_t dst = ampr_u64(chain.read.dst), len = ampr_u64(chain.read.len), offset = ampr_u64(chain.read.offset);
    const uint64_t done = ampr_u64(chain.done);
    const char *error = rl_orbis_apr_read_file(ampr_u32(chain.read.id), dst, len, offset);
    if (error)
        apr_stop(api, error);
    if (!apr_range(done, 8, RL_VM_R | RL_VM_W))
        apr_stop(api, "completion storage became inaccessible");
    rl_cw_written(done, 8);
    rl_stlr(rl_orbis_mem(), done, 8, ampr_u64(4));
    rl_dirty_mark_vm(rl_orbis_vm(), done, 8);
    return 0;
}

#define APR_READ_TAG UINT32_C(0x524c4101)
#define APR_DONE_TAG UINT64_C(0x524c4102)

typedef struct apr_read_record {
    uint32_t tag, id;
    uint64_t dst, len, offset;
} apr_read_record;

typedef struct apr_chain {
    apr_read_record read;
    uint64_t done_tag, done;
} apr_chain;

_Static_assert(sizeof(apr_read_record) == 32 && sizeof(apr_chain) == 48, "APR private record size");

static bool apr_range(uint64_t addr, uint64_t bytes, uint32_t perm)
{
    return addr && bytes && bytes <= SIZE_MAX && addr <= UINT64_MAX - bytes &&
           rl_orbis_guest_accessible(addr, (size_t)bytes, perm);
}

static _Noreturn void apr_stop(const char *api, const char *why)
{
    rl_orbis_stop("orbis-apr", "%s: %s", api, why);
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
    const uint32_t cursor[2] = {0};
    if ((cap != 0x100 && cap != 0x1000) || (buf & 3) || overlap(obj, 40, buf, cap) ||
        !apr_range(buf, cap, RL_VM_R | RL_VM_W) || (cap == 0x1000 && !measured_reset_pair(state, buf)) ||
        !rl_orbis_write(obj + offsetof(ampr_object, used), cursor, sizeof cursor))
        apr_stop(api, "unsupported attached buffer state");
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
    const uint64_t buf = ampr_u64(state.buffer);
    const uint32_t cap = ampr_u32(state.capacity);
    if (state.used || state.count || cap != 0x100 || (buf & 3) || overlap(obj, 40, buf, cap) ||
        !apr_range(buf, cap, RL_VM_R | RL_VM_W))
        apr_stop(api, "unsupported command buffer state or insufficient space");
    if (!apr_range(dst, len, RL_VM_W) || overlap(dst, len, obj, 40) || overlap(dst, len, buf, cap))
        apr_stop(api, "destination is not writable or overlaps command state");
    const apr_read_record cmd = { ampr_u32(APR_READ_TAG), ampr_u32(id), ampr_u64(dst), ampr_u64(len), ampr_u64(offset) };
    const uint32_t cursor[] = { ampr_u32(sizeof cmd), ampr_u32(1) };
    if (!rl_orbis_write(buf, &cmd, sizeof cmd) || !rl_orbis_write(obj + offsetof(ampr_object, used), cursor, sizeof cursor))
        apr_stop(api, "could not append read");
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
    const uint64_t signal[] = { ampr_u64(APR_DONE_TAG), ampr_u64(dst) };
    const uint32_t cursor[] = { ampr_u32(sizeof(apr_chain)), ampr_u32(2) };
    if (!rl_orbis_write(buf + sizeof read, signal, sizeof signal) ||
        !rl_orbis_write(obj + offsetof(ampr_object, used), cursor, sizeof cursor))
        apr_stop(api, "could not append completion");
    return true;
}

uint64_t h_sceKernelAprSubmitCommandBuffer(rl_orbis_call *k)
{
    const char *api = "sceKernelAprSubmitCommandBuffer";
    const uint64_t obj = k->a[0];
    const uint32_t flags = (uint32_t)k->a[1];
    if (flags != 1)
        rl_orbis_stop("orbis-apr", "%s: unsupported submit flags %#x", api, flags);
    ampr_object state;
    apr_chain chain;
    if (!apr_range(obj, 40, RL_VM_R) || !rl_orbis_read(obj, &state, sizeof state) || !apr_pair(obj, state, &chain))
        apr_stop(api, "unsupported command sequence");
    const uint64_t buf = ampr_u64(state.buffer), cap = ampr_u32(state.capacity);
    const uint64_t dst = ampr_u64(chain.read.dst), len = ampr_u64(chain.read.len), offset = ampr_u64(chain.read.offset);
    const uint64_t done = ampr_u64(chain.done);
    if (!len || offset > INT64_MAX || len > INT64_MAX - offset)
        apr_stop(api, "unsupported file range");
    if (!apr_range(dst, len, RL_VM_W) || overlap(dst, len, obj, 40) || overlap(dst, len, buf, cap))
        apr_stop(api, "destination is not writable or overlaps command state");
    if ((done & 7) || !apr_range(done, 8, RL_VM_R | RL_VM_W) || overlap(done, 8, dst, len) ||
        overlap(done, 8, buf, cap) || overlap(done, 8, obj, 40))
        apr_stop(api, "unsupported completion storage");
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

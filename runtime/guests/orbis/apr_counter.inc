#define APR_LOCAL_CPU_END UINT64_C(0x80000000000)

enum { APR_LOCAL_SLOTS = 16, APR_LOCAL_STEPS = RL_PRT_MAX, APR_LOCAL_CAP = RL_PRT_MAX * 64 };

typedef enum apr_local_kind {
    APR_STORE, APR_WAIT, APR_READ, APR_SIGNAL, APR_WAIT_READ, APR_COMPLETE, APR_COPY_COUNTER,
    APR_TIME, APR_TIME_COMPLETE, APR_NOP, APR_MARK_SET, APR_MARK_PUSH, APR_MARK_POP,
    AMM_MAP, AMM_ALLOCATE, AMM_UNMAP,
} apr_local_kind;

typedef struct apr_local_step {
    apr_local_kind kind;
    uint64_t addr, value, offset;
    uint32_t index, mask, compare;
} apr_local_step;

typedef struct apr_local_list {
    uint64_t object, buffer;
    uint32_t capacity, used, count, cursor, ticket;
    bool pending, running, failed, submitted, amm, id_published, stale;
    uint64_t order, result, id;
    uint32_t step_room, saved_room;
    apr_local_step *steps;
    uint8_t *saved;
} apr_local_list;

static const char *const apr_local_commands[] = {
    [APR_STORE] = "sceAmprCommandBufferWriteCounter_04_00",
    [APR_WAIT] = "sceAmprCommandBufferWaitOnCounter_04_00",
    [APR_READ] = "sceAmprAprCommandBufferReadFile",
    [APR_SIGNAL] = "sceAmprCommandBufferWriteAddress_04_00",
    [APR_WAIT_READ] = "AprWaitRead",
    [APR_COMPLETE] = "sceAmprCommandBufferWriteAddressOnCompletion",
    [APR_COPY_COUNTER] = "sceAmprCommandBufferWriteAddressFromCounter_04_00",
    [APR_TIME] = "sceAmprCommandBufferWriteAddressFromTimeCounter_04_00",
    [APR_TIME_COMPLETE] = "sceAmprCommandBufferWriteAddressFromTimeCounterOnCompletion",
    [APR_NOP] = "sceAmprCommandBufferNop",
    [APR_MARK_SET] = "sceAmprCommandBufferSetMarker",
    [APR_MARK_PUSH] = "sceAmprCommandBufferPushMarker",
    [APR_MARK_POP] = "sceAmprCommandBufferPopMarker",
    [AMM_MAP] = "sceAmprAmmCommandBufferMapAsPrt",
    [AMM_ALLOCATE] = "sceAmprAmmCommandBufferAllocatePaForPrt",
    [AMM_UNMAP] = "sceAmprAmmCommandBufferUnmapToPrt",
};

static pthread_mutex_t apr_local_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t apr_local_changed = PTHREAD_COND_INITIALIZER;
static apr_local_list apr_local_lists[APR_LOCAL_SLOTS];
static uint32_t apr_local_values[256], apr_local_issued;
static uint64_t apr_local_generation, apr_local_order;
static uint32_t amm_issued;
static unsigned apr_local_inflight;
static bool apr_local_resetting;

#include "apr_owner.inc"

static bool apr_local_enabled(const char *name)
{
    return rl_orbis_ps5_space() && rl_orbis_local_control(name);
}

static bool apr_local_read_kind(apr_local_kind kind)
{
    return kind == APR_READ || kind == APR_WAIT_READ;
}

static bool apr_local_output_kind(apr_local_kind kind)
{
    return kind == APR_SIGNAL || kind == APR_COMPLETE || kind == APR_COPY_COUNTER || kind == APR_TIME || kind == APR_TIME_COMPLETE;
}

static bool amm_enabled(const char *api)
{
    return apr_local_enabled(api) && rl_orbis_vm()->size == RL_AMM_END;
}

static void apr_local_warn(const char *name, atomic_bool *logged, const char *behavior)
{
    if (!atomic_exchange(logged, true))
        rl_log(RL_LOG_WARN, "orbis-assume", "%s: LOCAL ONLY; %s", name, behavior);
}

static void apr_local_reset_locked(void)
{
    apr_local_resetting = true;
    ++apr_local_generation;
    pthread_cond_broadcast(&apr_local_changed);
    while (apr_local_inflight)
        pthread_cond_wait(&apr_local_changed, &apr_local_lock);
    apr_packed_clear();
    for (unsigned i = 0; i < APR_LOCAL_SLOTS; ++i)
        apr_list_release(apr_local_lists + i);
    memset(apr_local_values, 0, sizeof apr_local_values);
    apr_local_issued = amm_issued = 0;
    apr_local_order = 0;
    apr_local_resetting = false;
}

static apr_local_list *apr_local_find(uint64_t obj)
{
    for (unsigned i = 0; i < APR_LOCAL_SLOTS; ++i)
        if (apr_local_lists[i].object == obj)
            return apr_local_lists + i;
    return NULL;
}

static bool apr_local_tracked(uint64_t obj)
{
    pthread_mutex_lock(&apr_local_lock);
    const bool tracked = obj && apr_local_find(obj);
    pthread_mutex_unlock(&apr_local_lock);
    return tracked;
}

static bool apr_local_state(uint64_t obj, size_t size, ampr_object *s)
{
    if ((obj & 7) || !apr_range(obj, size, RL_VM_RW) || !rl_orbis_read(obj, s, sizeof *s))
        return false;
    const uint64_t buf = ampr_u64(s->buffer);
    const uint32_t cap = ampr_u32(s->capacity), used = ampr_u32(s->used);
    return !s->unknown && !((buf | cap | used) & 3) && used <= cap && cap <= (64u << 20) &&
           !overlap(obj, size, buf, cap) && apr_range(buf, cap, RL_VM_RW);
}

/** @brief The caller holds apr_local_lock through the entire comparison. */
static bool apr_local_matches(apr_local_list *p)
{
    static uint8_t current[64 * 1024];
    ampr_object s;
    const size_t prefix = rl_orbis_vm()->size == RL_AMM_END && !apr_leading_read(p) ? sizeof s : 40;
    bool matches = !p->stale && apr_local_state(p->object, prefix, &s) && ampr_u64(s.buffer) == p->buffer &&
           ampr_u32(s.capacity) == p->capacity && ampr_u32(s.used) == p->used && ampr_u32(s.count) == p->count;
    for (uint32_t at = 0; matches && at < p->used;) {
        const uint32_t n = p->used - at < sizeof current ? p->used - at : (uint32_t)sizeof current;
        matches = rl_orbis_read(p->buffer + at, current, n) && !memcmp(p->saved + at, current, n);
        at += n;
    }
    if (!matches && apr_leading_read(p))
        p->stale = true;
    return matches;
}

static bool apr_local_forget(uint64_t obj, bool clear)
{
    bool ok = true;
    pthread_mutex_lock(&apr_local_lock);
    apr_local_list *p = obj ? apr_local_find(obj) : NULL;
    if (p) {
        const uint32_t cursor[2] = {0};
        ok = !p->pending && (!clear || (apr_local_matches(p) &&
             rl_orbis_write(obj + offsetof(ampr_object, used), cursor, sizeof cursor)));
        if (ok)
            p->object = 0;
    } else if (clear) {
        ok = false;
    }
    pthread_mutex_unlock(&apr_local_lock);
    return ok;
}

static bool apr_local_rebind(uint64_t obj, uint64_t buffer, uint32_t cap, bool locked)
{
    const ampr_object fresh = { .capacity = ampr_u32(cap), .buffer = ampr_u64(buffer) };
    if (!locked)
        pthread_mutex_lock(&apr_local_lock);
    apr_local_list *p = apr_local_find(obj);
    const bool ok = p && !p->pending && apr_local_matches(p) && rl_orbis_write(obj, &fresh, sizeof fresh);
    if (ok)
        p->object = 0;
    if (!locked)
        pthread_mutex_unlock(&apr_local_lock);
    return ok;
}

static bool apr_local_span(const apr_local_list *p, uint64_t addr, uint64_t len, uint32_t perm)
{
    return apr_range(addr, len, perm) && !overlap(addr, len, p->object, p->amm ? sizeof(ampr_object) : 40) &&
           !overlap(addr, len, p->buffer, p->capacity);
}

static bool apr_local_read_span(const apr_local_list *p, const apr_local_step *step)
{
    if (apr_local_span(p, step->addr, step->value, RL_VM_W))
        return true;
    return step->kind == APR_WAIT_READ && !p->amm && step->value <= UINT32_MAX &&
           !overlap(step->addr, step->value, p->object, 40) &&
           !overlap(step->addr, step->value, p->buffer, p->capacity) &&
           rl_orbis_apr_uncommitted_prt(step->addr, step->value);
}

static bool apr_local_read_list(const apr_local_list *p)
{
    return apr_leading_read(p) || (p->count > 1 && apr_local_read_kind(p->steps[1].kind)) ||
           (p->count > 2 && p->steps[0].kind == APR_STORE && p->steps[1].kind == APR_WAIT &&
            p->steps[2].kind == APR_WAIT_READ);
}

static bool apr_local_follows(const apr_local_list *p, apr_local_kind kind)
{
    if (!p->count)
        return kind == APR_STORE || kind == APR_WAIT || kind == APR_COPY_COUNTER || kind >= AMM_MAP;
    const apr_local_kind last = p->steps[p->count - 1].kind;
    if (apr_local_read_list(p)) {
        if (apr_local_read_kind(kind))
            return last == APR_WAIT || apr_local_read_kind(last);
        if (kind == APR_WAIT)
            return apr_local_read_kind(last) || last == APR_SIGNAL;
        return kind == APR_COMPLETE || (kind == APR_SIGNAL && last != APR_COMPLETE);
    }
    if (apr_local_read_kind(kind))
        return last == APR_WAIT && (p->count == 1 ||
               (kind == APR_WAIT_READ && p->count == 2 && p->steps[0].kind == APR_STORE));
    if (kind >= AMM_MAP)
        return true;
    if (kind == APR_STORE)
        return last == APR_STORE || rl_orbis_vm()->size == RL_AMM_END;
    if (kind == APR_WAIT)
        return rl_orbis_vm()->size == RL_AMM_END || last == APR_SIGNAL;
    if (kind == APR_SIGNAL)
        return last != APR_STORE || rl_orbis_vm()->size == RL_AMM_END;
    return true;
}

static const char *apr_packed_cursor(apr_packed_owner *o, ampr_object s)
{
    if (o->stale || ampr_u64(s.buffer) != o->buffer || ampr_u32(s.capacity) != o->capacity ||
        ampr_u32(s.used) != (o->list ? o->list->used : 0) || ampr_u32(s.count) != (o->list ? o->list->count : 0)) {
        o->stale = true;
        return o->list ? "packed wait: changed cursor" : "packed wait: stale cursor";
    }
    return NULL;
}

static const char *apr_packed_match(apr_packed_owner *o, ampr_object s)
{
    const char *error = apr_packed_cursor(o, s);
    if (error)
        return error;
    if (o->list && !apr_local_matches(o->list)) {
        o->stale = true;
        return "packed wait: changed bytes";
    }
    return NULL;
}

static const char *apr_packed_wait(apr_packed_owner *o, uint64_t obj, ampr_object state)
{
    if (apr_storage_busy(obj, ampr_u64(state.buffer), ampr_u32(state.capacity)))
        return "packed wait: aliased storage";
    if (!o) {
        if (apr_peers(obj, obj, 40, APR_ANY_OWNER) || apr_peers(obj, ampr_u64(state.buffer), ampr_u32(state.capacity), APR_ANY_OWNER))
            return "packed wait: aliased storage";
        return "packed wait: no producer";
    }
    if (!apr_local_enabled("AprPackedWait") || !apr_lists() || !apr_capacity(o->capacity, 0))
        return "packed wait: opt-in removed";
    const char *error = apr_packed_match(o, state);
    if (error)
        return error;
    apr_local_list *p = o->list;
    if (!p || !p->count)
        return "packed wait: no reads";
    if (p->submitted)
        return "packed wait: already submitted";
    if (o->shortcut)
        return "packed wait: same-buffer shortcut";
    if (p->steps[p->count - 1].kind != APR_READ)
        return "packed wait: signal prefix";
    return apr_local_preflight(p, 0, 0);
}

static uint64_t apr_local_append(const char *api, uint64_t obj, apr_local_step step, uint32_t bytes)
{
    if (!apr_local_enabled(api))
        apr_stop(api, "import is not implemented for this command list without its exact opt-in");
    const char *error = NULL;
    bool full = false;
    pthread_mutex_lock(&apr_local_lock);
    apr_local_list *p = apr_local_find(obj);
    ampr_object state;
    const size_t prefix = rl_orbis_vm()->size == RL_AMM_END && !apr_local_read_kind(step.kind) ? sizeof state : 40;
    apr_packed_owner *o = apr_strict && obj ? apr_owner(obj) : NULL;
    const bool valid = obj && !apr_local_resetting && apr_local_state(obj, prefix, &state);
    const bool promote = valid && apr_strict && !p && step.kind == APR_WAIT &&
                         (state.used || state.count || (o && o->list));
    if (promote) {
        error = apr_packed_wait(o, obj, state);
    } else if (!valid || (p ? (p->submitted || !apr_local_matches(p)) : (state.used || state.count || (o && o->list)))) {
        if (o && !apr_busy(o))
            o->stale = true;
        if (!valid && p && apr_leading_read(p) && !p->submitted)
            p->stale = true;
        error = "unsupported command buffer state";
    } else if (apr_strict && apr_storage_busy(obj, ampr_u64(state.buffer), ampr_u32(state.capacity))) {
        error = "command buffer overlaps another tracked list";
    }
    apr_local_list *slot = NULL, *fresh = NULL;
    if (!error && !p) {
        slot = apr_local_find(0);
        if (!slot && apr_strict)
            slot = apr_available_slot(obj, ampr_u64(state.buffer), ampr_u32(state.capacity));
        if (!slot)
            error = "local command list slots exhausted";
        else if (promote)
            p = o->list;
        else if (!slot->object)
            p = slot;
        else if (!(p = fresh = calloc(1, sizeof *fresh)))
            error = "local command list allocation failed";
    }
    if (!error) {
        if (!p->object) {
            p->buffer = ampr_u64(state.buffer);
            p->capacity = ampr_u32(state.capacity);
            p->used = p->count = p->cursor = p->ticket = 0;
            p->pending = p->running = p->failed = p->submitted = p->amm = p->id_published = p->stale = false;
            p->result = p->id = p->order = 0;
        }
        for (unsigned i = 0; !apr_strict && i < APR_LOCAL_SLOTS && !error; ++i)
            if (apr_local_lists + i != p && apr_local_lists[i].object &&
                overlap(apr_local_lists[i].buffer, apr_local_lists[i].capacity, p->buffer, p->capacity))
                error = "command buffer overlaps another tracked list";
        if (error || !apr_local_follows(p, step.kind)) {
            error = error ? error : "unsupported command sequence";
        } else if ((apr_local_read_kind(step.kind) && !apr_local_read_span(p, &step)) ||
                   (apr_local_output_kind(step.kind) && !apr_local_span(p, step.addr, 8, RL_VM_W))) {
            error = "invalid or overlapping command output";
        } else if (bytes > p->capacity - p->used || (!(apr_strict && apr_local_read_list(p)) &&
                   (p->count == APR_LOCAL_STEPS || bytes > APR_LOCAL_CAP - p->used))) {
            full = true;
        } else if (!apr_list_reserve(p, bytes)) {
            error = "local command list allocation failed";
        } else {
            const uint32_t cursor[] = { ampr_u32(p->used + bytes), ampr_u32(p->count + 1) };
            if (!rl_orbis_read(p->buffer + p->used, p->saved + p->used, bytes) ||
                !rl_orbis_write(obj + offsetof(ampr_object, used), cursor, sizeof cursor)) {
                error = "command span or cursor became inaccessible";
            } else {
                if (slot && apr_strict)
                    apr_claim(obj, p->buffer, p->capacity);
                p->object = obj;
                p->steps[p->count++] = step;
                p->used += bytes;
                if (slot && slot != p)
                    apr_list_move(slot, p);
                apr_drop(o);
            }
        }
    }
    apr_list_free(fresh);
    pthread_mutex_unlock(&apr_local_lock);
    if (error)
        apr_stop(api, error);
    if (full)
        return AMPR_EBUSY;
    static atomic_bool logged[sizeof apr_local_commands / sizeof *apr_local_commands];
    apr_local_warn(api, logged + step.kind, "assumed host-only command and cursor size");
    return 0;
}

uint64_t h_sceAmprCommandBufferGetBufferBaseAddress(rl_orbis_call *k)
{
    const char *api = "sceAmprCommandBufferGetBufferBaseAddress";
    ampr_object state;
    if (!apr_local_enabled(api))
        rl_orbis_stop_import_args(k->a, "orbis-import-abi", api, "import is not implemented");
    if (!apr_local_state(k->a[0], sizeof state, &state))
        apr_stop(api, "unsupported attached buffer");
    static atomic_bool logged;
    apr_local_warn(api, &logged, "assumed attached backing address");
    return ampr_u64(state.buffer);
}

static uint64_t apr_local_counter(rl_orbis_call *k, apr_local_kind kind)
{
    const char *api = apr_local_commands[kind];
    if (!apr_local_enabled(api))
        rl_orbis_stop_import_args(k->a, "orbis-import-abi", api, "import is not implemented");
    const uint8_t index = (uint8_t)k->a[1], compare = (uint8_t)k->a[4], use_mask = (uint8_t)k->a[5];
    uint32_t mask = UINT32_MAX;
    if ((uint8_t)k->a[2] != 1)
        apr_stop(api, "unsupported counter width");
    if (kind == APR_STORE) {
        if (index >= 128 || compare || use_mask)
            apr_stop(api, "unsupported counter store");
    } else {
        uint64_t stack[2];
        if (compare > 6 || use_mask > 1 || !rl_orbis_import_stack_read(k, stack, sizeof stack) || (uint8_t)ampr_u64(stack[1]))
            apr_stop(api, "unsupported counter wait");
        if (use_mask)
            mask = (uint32_t)ampr_u64(stack[0]);
    }
    const apr_local_step step = { .kind = kind, .value = (uint32_t)k->a[3], .index = index, .mask = mask, .compare = compare };
    return apr_local_append(api, k->a[0], step, kind == APR_STORE ? 24 : 40);
}

uint64_t h_sceAmprCommandBufferWriteCounter_04_00(rl_orbis_call *k) { return apr_local_counter(k, APR_STORE); }
uint64_t h_sceAmprCommandBufferWaitOnCounter_04_00(rl_orbis_call *k) { return apr_local_counter(k, APR_WAIT); }

static bool apr_local_ready(const apr_local_step *s, const uint32_t counters[256])
{
    const uint32_t high = UINT32_C(0x80000000);
    const uint32_t value = counters[s->index] & s->mask, ref = (uint32_t)s->value & s->mask;
    switch (s->compare) {
    case 0: return value == ref;
    case 1: return value > ref;
    case 2: return value < ref;
    case 3: return value != ref;
    case 4: return value - ref < high;
    case 5: return (value ^ high) > (ref ^ high);
    case 6: return (value ^ high) < (ref ^ high);
    }
    return false;
}

typedef struct apr_range_end {
    uint64_t start, end;
} apr_range_end;

static int apr_range_order(const void *a, const void *b)
{
    const apr_range_end *x = a, *y = b;
    return (x->start > y->start) - (x->start < y->start);
}

/** @brief False only when every read destination and output is disjoint.
 * Invalid spans and a failed allocation return true, so the caller compares pairs. */
static bool apr_outputs_may_touch(const apr_local_list *p)
{
    apr_range_end *ranges = malloc(p->count * sizeof *ranges);
    if (!ranges)
        return true;
    size_t n = 0;
    bool touch = false;
    for (uint32_t i = 0; i < p->count && !touch; ++i) {
        const apr_local_step *s = p->steps + i;
        const bool read = apr_local_read_kind(s->kind);
        if (!read && !apr_local_output_kind(s->kind))
            continue;
        const uint64_t len = read ? s->value : 8;
        touch = !len || s->addr > UINT64_MAX - len;
        ranges[n++] = (apr_range_end){ s->addr, s->addr + len };
    }
    if (!touch && n > 1) {
        qsort(ranges, n, sizeof *ranges, apr_range_order);
        for (size_t i = 1; i < n && !touch; ++i)
            touch = ranges[i].start < ranges[i - 1].end;
    }
    free(ranges);
    return touch;
}

static const char *apr_local_preflight(apr_local_list *p, uint64_t result, uint64_t id)
{
    ampr_object state;
    if (!apr_local_state(p->object, 40, &state) || !apr_local_matches(p)) {
        if (apr_leading_read(p))
            p->stale = true;
        return "command cursor or backing bytes changed";
    }
    const bool packed = apr_leading_read(p);
    if (packed && (!apr_local_enabled("AprPackedWait") || !apr_lists() || !apr_capacity(p->capacity, p->used)))
        return "packed list opt-in removed";
    if (apr_strict && (apr_storage_busy(p->object, p->buffer, p->capacity) ||
                       (result && apr_peer(p->object, result, 4)) || (id && apr_peer(p->object, id, 4))))
        return "command storage overlaps a live list";
    if (p->count > 1 && p->steps[p->count - 1].kind == APR_WAIT &&
        (rl_orbis_vm()->size != RL_AMM_END || apr_local_read_list(p)))
        return "trailing counter wait";
    if ((result && ((result & 3) || result >= APR_LOCAL_CPU_END || !apr_local_span(p, result, 4, RL_VM_W))) ||
        (id && ((id & 3) || id >= APR_LOCAL_CPU_END || !apr_local_span(p, id, 4, RL_VM_W))) ||
        (result && id && overlap(result, 4, id, 4)))
        return "invalid or overlapping submit outputs";
    const bool pairs = !packed || apr_outputs_may_touch(p);
    for (unsigned i = 0; i < p->count; ++i) {
        const apr_local_step *s = p->steps + i;
        if (!apr_local_enabled(apr_local_commands[s->kind]))
            return "command opt-in was removed";
        if (s->kind >= AMM_MAP)
            return "AMM mappings require AMM submission";
        if (!apr_local_read_kind(s->kind) && !apr_local_output_kind(s->kind))
            continue;
        const bool read = apr_local_read_kind(s->kind);
        const uint64_t len = read ? s->value : 8;
        if (packed && read && (!s->index || s->index > 511 || !rl_orbis_apr_file_known(s->index) ||
                               !len || len > UINT32_MAX || s->offset > INT64_MAX - len))
            return "invalid packed file range";
        if ((apr_strict && apr_peer(p->object, s->addr, len)) ||
            (read ? !apr_local_read_span(p, s) : !apr_local_span(p, s->addr, len, RL_VM_RW)) ||
            (result && overlap(s->addr, len, result, 4)) || (id && overlap(s->addr, len, id, 4)))
            return "invalid or overlapping command output";
        for (unsigned j = 0; pairs && j < i; ++j) {
            const apr_local_step *other = p->steps + j;
            if (packed && read && apr_local_read_kind(other->kind) && overlap(s->addr, len, other->addr, other->value))
                return "packed read destinations overlap";
            if ((apr_local_output_kind(other->kind) && overlap(s->addr, len, other->addr, 8)) ||
                (!read && apr_local_read_kind(other->kind) && overlap(s->addr, len, other->addr, other->value)))
                return "command outputs overlap";
        }
    }
    return NULL;
}

static const char *apr_local_advance(apr_local_list *p)
{
    for (; p->cursor < p->count; ++p->cursor) {
        const apr_local_step *s = p->steps + p->cursor;
        switch (s->kind) {
        case APR_STORE:
            apr_local_values[s->index] = (uint32_t)s->value;
            if (apr_local_read_list(p)) {
                ++p->cursor;
                return NULL;
            }
            break;
        case APR_WAIT:
            if (!apr_local_ready(s, apr_local_values))
                return NULL;
            break;
        case APR_READ:
        case APR_WAIT_READ: {
            if (apr_strict && (!apr_local_enabled(apr_local_commands[s->kind]) || apr_peer(p->object, s->addr, s->value)))
                return "invalid packed read at execution";
            if (!apr_local_span(p, s->addr, s->value, RL_VM_W))
                return rl_orbis_apr_uncommitted_prt(s->addr, s->value) ?
                    "APR read destination still unbacked at execution" : "invalid or overlapping APR read destination at execution";
            if (apr_strict)
                apr_peers(p->object, s->addr, s->value, APR_RETIRE_IDLE);
            const apr_local_step read = *s;
            const uint64_t generation = apr_local_generation;
            p->running = true;
            ++apr_local_inflight;
            pthread_mutex_unlock(&apr_local_lock);
            const char *error = rl_orbis_apr_read_file(read.index, read.addr, read.value, read.offset);
            pthread_mutex_lock(&apr_local_lock);
            p->running = false;
            --apr_local_inflight;
            if (apr_local_resetting)
                pthread_cond_broadcast(&apr_local_changed);
            if (generation != apr_local_generation)
                return "local command list session reset";
            if (error)
                return error;
            if (!apr_local_matches(p))
                return "command cursor or backing bytes changed during read";
            if (apr_leading_read(p) && (!apr_local_enabled("AprPackedWait") || !apr_lists()))
                return "packed list opt-in removed during read";
            break;
        }
        case APR_SIGNAL:
        case APR_COMPLETE:
        case APR_COPY_COUNTER:
        case APR_TIME:
        case APR_TIME_COMPLETE: {
            if ((apr_strict && apr_peer(p->object, s->addr, 8)) || !apr_local_span(p, s->addr, 8, RL_VM_RW))
                return "signal became inaccessible";
            const uint64_t value = s->kind == APR_COPY_COUNTER ? apr_local_values[s->index] :
                s->kind == APR_TIME || s->kind == APR_TIME_COMPLETE ? h_sceKernelGetProcessTimeCounter(NULL) : s->value;
            if (apr_strict)
                apr_peers(p->object, s->addr, 8, APR_RETIRE_IDLE);
            rl_fast_writer_notice(s->addr, 8, "history APR local");
            rl_cw_written(s->addr, 8);
            rl_stlr(rl_orbis_mem(), s->addr, 8, ampr_u64(value));
            rl_dirty_mark_vm(rl_orbis_vm(), s->addr, 8);
            break;
        }
        case APR_NOP:
        case APR_MARK_SET:
        case APR_MARK_PUSH:
        case APR_MARK_POP:
            break;
        case AMM_MAP:
        case AMM_ALLOCATE:
        case AMM_UNMAP:
            return "AMM mappings require AMM submission";
        }
    }
    p->pending = false;
    pthread_cond_broadcast(&apr_local_changed);
    return NULL;
}

static const char *amm_advance(apr_local_list *p);

static const char *apr_local_pump(void)
{
    uint64_t after[2] = {0};
    for (;;) {
        apr_local_list *next = NULL;
        for (unsigned i = 0; i < APR_LOCAL_SLOTS; ++i) {
            apr_local_list *p = apr_local_lists + i;
            if (p->pending && !p->running && !p->failed && p->order > after[p->amm] &&
                (!next || (p->amm != next->amm ? p->amm : p->order < next->order)))
                next = p;
        }
        if (!next)
            return NULL;
        const uint32_t before = next->cursor;
        const char *error = next->amm ? amm_advance(next) : apr_local_preflight(next, 0, 0);
        if (!error && !next->amm)
            error = apr_local_advance(next);
        if (error) {
            if (!next->amm || next->cursor)
                next->failed = true;
            return error;
        }
        if (next->pending && next->cursor == before)
            after[next->amm] = next->order;
        else
            after[0] = after[1] = 0;
    }
}

static uint64_t apr_local_submit(rl_orbis_call *k, const char *api, uint64_t result, uint64_t id, atomic_bool *logged)
{
    if (!apr_local_enabled(api) || (uint32_t)k->a[1] != 1)
        apr_stop(api, "unsupported submit or wait variant");
    pthread_mutex_lock(&apr_local_lock);
    apr_local_list *p = k->a[0] ? apr_local_find(k->a[0]) : NULL;
    const char *error = (apr_local_resetting || !p || p->submitted || apr_local_issued == UINT32_MAX || apr_local_order == UINT64_MAX) ? "no unsubmitted local command list" :
                        apr_local_preflight(p, result, id);
    if (!error) {
        const uint32_t ticket = apr_local_issued + 1, encoded = ampr_u32(ticket), zero = 0;
        if (apr_strict && result)
            apr_peers(p->object, result, 4, APR_RETIRE_IDLE);
        if (apr_strict && id)
            apr_peers(p->object, id, 4, APR_RETIRE_IDLE);
        if ((result && !rl_orbis_write(result, &zero, sizeof zero)) || (id && !rl_orbis_write(id, &encoded, sizeof encoded))) {
            error = "submit output became inaccessible";
        } else {
            apr_local_issued = p->ticket = ticket;
            p->order = ++apr_local_order;
            p->submitted = p->pending = true;
            error = apr_local_pump();
        }
    }
    pthread_mutex_unlock(&apr_local_lock);
    if (error)
        apr_stop(api, error);
    apr_local_warn(api, logged, "assumed priority-one local queue and 32-bit ticket/status");
    return 0;
}

uint64_t h_sceKernelAprSubmitCommandBufferAndGetResult(rl_orbis_call *k)
{
    const char *api = "sceKernelAprSubmitCommandBufferAndGetResult";
    if (!k->a[2] || !k->a[3])
        apr_stop(api, "unsupported submit or wait variant");
    static atomic_bool logged;
    return apr_local_submit(k, api, k->a[2], k->a[3], &logged);
}

uint64_t h_sceKernelAprSubmitCommandBufferAndGetId(rl_orbis_call *k)
{
    const char *api = "sceKernelAprSubmitCommandBufferAndGetId";
    if (!k->a[2])
        apr_stop(api, "unsupported submit or wait variant");
    static atomic_bool logged;
    return apr_local_submit(k, api, 0, k->a[2], &logged);
}

static bool apr_local_pending(uint32_t ticket)
{
    for (unsigned i = 0; i < APR_LOCAL_SLOTS; ++i)
        if (apr_local_lists[i].pending && !apr_local_lists[i].amm && apr_local_lists[i].ticket == ticket)
            return true;
    return false;
}

uint64_t h_sceKernelAprWaitCommandBuffer(rl_orbis_call *k)
{
    const char *api = "sceKernelAprWaitCommandBuffer";
    if (!apr_local_enabled(api))
        apr_stop(api, "unsupported submit or wait variant");
    const uint32_t ticket = (uint32_t)k->a[0];
    const char *error = NULL;
    pthread_mutex_lock(&apr_local_lock);
    const uint64_t generation = apr_local_generation;
    if (apr_local_resetting || !ticket || ticket > apr_local_issued) {
        error = "no matching local completion";
    } else {
        while (apr_local_pending(ticket) && generation == apr_local_generation) {
            if (pthread_cond_wait(&apr_local_changed, &apr_local_lock)) {
                error = "local wait failed";
                break;
            }
        }
        if (generation != apr_local_generation)
            error = "local command list session reset";
    }
    pthread_mutex_unlock(&apr_local_lock);
    if (error)
        apr_stop(api, error);
    static atomic_bool logged;
    apr_local_warn(api, &logged, "assumed blocking wait on a local ticket");
    return 0;
}

static bool amm_stage(const apr_local_list *p, rl_prt_output *out, unsigned *count, uint64_t addr, uint64_t value, unsigned size)
{
    if (addr >= RL_AMM_START || (addr & (size - 1)) || !apr_local_span(p, addr, size, RL_VM_RW))
        return false;
    for (unsigned i = 0; i < *count; ++i)
        if (overlap(addr, size, out[i].addr, out[i].size))
            return false;
    out[(*count)++] = (rl_prt_output){addr, size == 4 ? ampr_u32((uint32_t)value) : ampr_u64(value), size};
    return true;
}

static const char *amm_ordered(apr_local_list *p, rl_prt_output *out)
{
    for (; p->cursor < p->count; ++p->cursor) {
        const apr_local_step *s = p->steps + p->cursor;
        if (s->kind >= AMM_MAP) {
            const rl_prt_op op = {s->addr, s->value, s->index, s->mask};
            if (!rl_orbis_prt_apply(&op, 1))
                return "ordered AMM mapping failed";
        } else if (s->kind == APR_STORE) {
            apr_local_values[s->index] = (uint32_t)s->value;
        } else if (s->kind == APR_WAIT && !apr_local_ready(s, apr_local_values)) {
            if (p->id && !p->id_published && !rl_orbis_prt_transaction(NULL, 0, out, 1))
                return "submission ID became inaccessible";
            p->id_published = p->id != 0;
            return NULL;
        } else if (s->kind == APR_SIGNAL || s->kind == APR_COPY_COUNTER || s->kind == APR_TIME) {
            const uint64_t value = s->kind == APR_COPY_COUNTER ? apr_local_values[s->index] :
                s->kind == APR_TIME ? h_sceKernelGetProcessTimeCounter(NULL) : s->value;
            const rl_prt_output write = {s->addr, ampr_u64(value), 8};
            if (!rl_orbis_prt_transaction(NULL, 0, &write, 1))
                return "ordered AMM output failed";
        }
    }
    unsigned n = (p->id != 0) + (p->result != 0);
    for (unsigned i = 0; i < p->count; ++i) {
        const apr_local_step *s = p->steps + i;
        if (s->kind == APR_COMPLETE || s->kind == APR_TIME_COMPLETE) {
            const uint64_t value = s->kind == APR_TIME_COMPLETE ? h_sceKernelGetProcessTimeCounter(NULL) : s->value;
            out[n++] = (rl_prt_output){s->addr, ampr_u64(value), 8};
        }
    }
    if (!rl_orbis_prt_transaction(NULL, 0, out + p->id_published, n - p->id_published))
        return "ordered AMM completion failed";
    p->pending = false;
    pthread_cond_broadcast(&apr_local_changed);
    return NULL;
}

static const char *amm_advance(apr_local_list *p)
{
    uint32_t counters[256];
    rl_prt_op ops[RL_PRT_MAX];
    rl_prt_output out[RL_PRT_MAX + 2];
    unsigned memory = 0, n = 0;
    bool blocked = false, ordered = false;
    memcpy(counters, apr_local_values, sizeof counters);
    if (!apr_local_matches(p) || (p->id && !amm_stage(p, out, &n, p->id, p->ticket, 4)) ||
        (p->result && !amm_stage(p, out, &n, p->result, 0, 8)))
        return "invalid command list or submission output";
    for (unsigned i = 0; i < p->count; ++i) {
        const apr_local_step *s = p->steps + i;
        if (!amm_enabled(apr_local_commands[s->kind]))
            return "command opt-in was removed";
        if (s->kind >= AMM_MAP) {
            ordered |= i != memory;
            ops[memory++] = (rl_prt_op){s->addr, s->value, s->index, s->mask};
        } else if (s->kind == APR_STORE) {
            counters[s->index] = (uint32_t)s->value;
        } else if (s->kind == APR_WAIT) {
            blocked |= !apr_local_ready(s, counters);
        } else if (apr_local_read_kind(s->kind)) {
            return "APR reads require APR submission";
        } else if (apr_local_output_kind(s->kind)) {
            const uint64_t value = s->kind == APR_COPY_COUNTER ? counters[s->index] :
                s->kind == APR_TIME || s->kind == APR_TIME_COMPLETE ? h_sceKernelGetProcessTimeCounter(NULL) : s->value;
            if (!amm_stage(p, out, &n, s->addr, value, 8))
                return "invalid command completion output";
        }
    }
    if (ordered)
        return amm_ordered(p, out);
    const unsigned first = p->id_published;
    if (blocked) {
        if (p->id && !p->id_published && !rl_orbis_prt_transaction(NULL, 0, out, 1))
            return "submission ID became inaccessible";
        p->id_published = p->id != 0;
        return NULL;
    }
    if (!rl_orbis_prt_transaction(ops, memory, out + first, n - first))
        return "could not apply the AMM batch";
    memcpy(apr_local_values, counters, sizeof counters);
    p->pending = false;
    pthread_cond_broadcast(&apr_local_changed);
    return NULL;
}

static uint64_t amm_submit(rl_orbis_call *k, const char *api, uint64_t result, uint64_t id, atomic_bool *logged)
{
    if (!amm_enabled(api) || (uint32_t)k->a[2] > 2)
        apr_stop(api, "unsupported AMM submission");
    pthread_mutex_lock(&apr_local_lock);
    apr_local_list *p = NULL;
    for (unsigned i = 0; i < APR_LOCAL_SLOTS; ++i) {
        apr_local_list *list = apr_local_lists + i;
        if (list->object && list->buffer == k->a[0] && list->used == (uint32_t)k->a[1]) {
            p = list;
            break;
        }
    }
    const char *error = NULL;
    if (apr_local_resetting || !p || p->submitted || apr_local_order == UINT64_MAX || (id && amm_issued == UINT32_MAX)) {
        error = "no unsubmitted AMM command list";
    } else {
        p->amm = p->pending = p->submitted = true;
        p->ticket = id ? amm_issued + 1 : 0;
        p->result = result;
        p->id = id;
        p->order = ++apr_local_order;
        error = amm_advance(p);
        if (error && p->cursor) {
            p->failed = true;
        } else if (error) {
            p->amm = p->pending = p->submitted = false;
            p->order = p->id = p->result = p->ticket = 0;
        } else {
            if (id)
                amm_issued = p->ticket;
            if (!p->pending || p->cursor)
                error = apr_local_pump();
        }
    }
    pthread_mutex_unlock(&apr_local_lock);
    if (error)
        rl_orbis_stop_import_args(k->a, "orbis-ampr", api, error);
    apr_local_warn(api, logged, "assumed AMM submission, ordering and completion");
    return 0;
}

static bool amm_pending(uint32_t ticket)
{
    for (unsigned i = 0; i < APR_LOCAL_SLOTS; ++i)
        if (apr_local_lists[i].pending && apr_local_lists[i].amm && apr_local_lists[i].ticket == ticket)
            return true;
    return false;
}

uint64_t h_sceAmprAmmWaitCommandBufferCompletion(rl_orbis_call *k)
{
    const char *api = "sceAmprAmmWaitCommandBufferCompletion";
    const uint32_t ticket = (uint32_t)k->a[0];
    if (!amm_enabled(api))
        apr_stop(api, "unsupported AMM wait");
    pthread_mutex_lock(&apr_local_lock);
    const uint64_t generation = apr_local_generation;
    const char *error = NULL;
    if (apr_local_resetting || !ticket || ticket > amm_issued) {
        error = "no matching local completion";
    } else {
        while (generation == apr_local_generation && amm_pending(ticket)) {
            if (pthread_cond_wait(&apr_local_changed, &apr_local_lock)) {
                error = "local wait failed";
                break;
            }
        }
        if (generation != apr_local_generation)
            error = "local command list session reset";
    }
    pthread_mutex_unlock(&apr_local_lock);
    if (error)
        apr_stop(api, error);
    static atomic_bool logged;
    apr_local_warn(api, &logged, "assumed blocking wait on a local AMM ticket");
    return 0;
}

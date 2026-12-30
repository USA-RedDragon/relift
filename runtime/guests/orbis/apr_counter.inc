#define APR_LOCAL_CPU_END UINT64_C(0x80000000000)

enum { APR_LOCAL_SLOTS = 16, APR_LOCAL_STEPS = 64, APR_LOCAL_CAP = 0x1000 };

typedef enum apr_local_kind { APR_STORE, APR_WAIT, APR_READ, APR_SIGNAL } apr_local_kind;

typedef struct apr_local_step {
    apr_local_kind kind;
    uint64_t addr, value, offset;
    uint32_t index, mask, compare;
} apr_local_step;

typedef struct apr_local_list {
    uint64_t object, buffer;
    uint32_t capacity, used, count, cursor, ticket;
    bool pending, running;
    apr_local_step steps[APR_LOCAL_STEPS];
    uint8_t saved[APR_LOCAL_CAP];
} apr_local_list;

static const char *const apr_local_commands[] = {
    [APR_STORE] = "sceAmprCommandBufferWriteCounter_04_00",
    [APR_WAIT] = "sceAmprCommandBufferWaitOnCounter_04_00",
    [APR_READ] = "sceAmprAprCommandBufferReadFile",
    [APR_SIGNAL] = "sceAmprCommandBufferWriteAddress_04_00",
};

static pthread_mutex_t apr_local_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t apr_local_changed = PTHREAD_COND_INITIALIZER;
static apr_local_list apr_local_lists[APR_LOCAL_SLOTS];
static uint32_t apr_local_values[256], apr_local_issued;
static uint64_t apr_local_generation;
static unsigned apr_local_inflight;
static bool apr_local_resetting;

static bool apr_local_enabled(const char *name)
{
    return rl_orbis_ps5_space() && rl_orbis_local_control(name);
}

static void apr_local_warn(const char *name, atomic_bool *logged, const char *behavior)
{
    if (!atomic_exchange(logged, true))
        rl_log(RL_LOG_WARN, "orbis-assume", "%s: LOCAL ONLY; %s", name, behavior);
}

static void apr_local_reset(void)
{
    pthread_mutex_lock(&apr_local_lock);
    apr_local_resetting = true;
    ++apr_local_generation;
    pthread_cond_broadcast(&apr_local_changed);
    while (apr_local_inflight)
        pthread_cond_wait(&apr_local_changed, &apr_local_lock);
    memset(apr_local_lists, 0, sizeof apr_local_lists);
    memset(apr_local_values, 0, sizeof apr_local_values);
    apr_local_issued = 0;
    apr_local_resetting = false;
    pthread_mutex_unlock(&apr_local_lock);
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

static bool apr_local_matches(const apr_local_list *p)
{
    ampr_object s;
    uint8_t current[APR_LOCAL_CAP];
    return apr_local_state(p->object, 40, &s) && ampr_u64(s.buffer) == p->buffer &&
           ampr_u32(s.capacity) == p->capacity && ampr_u32(s.used) == p->used && ampr_u32(s.count) == p->count &&
           rl_orbis_read(p->buffer, current, p->used) && !memcmp(p->saved, current, p->used);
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

static bool apr_local_span(const apr_local_list *p, uint64_t addr, uint64_t len, uint32_t perm)
{
    return apr_range(addr, len, perm) && !overlap(addr, len, p->object, 40) && !overlap(addr, len, p->buffer, p->capacity);
}

static bool apr_local_follows(const apr_local_list *p, apr_local_kind kind)
{
    if (!p->count)
        return kind == APR_STORE || kind == APR_WAIT;
    const apr_local_kind last = p->steps[p->count - 1].kind;
    switch (kind) {
    case APR_STORE: return last == APR_STORE;
    case APR_WAIT: return last == APR_READ || last == APR_SIGNAL;
    case APR_READ: return last == APR_WAIT || last == APR_READ;
    case APR_SIGNAL: return last != APR_STORE;
    }
    return false;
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
    if (apr_local_resetting || !apr_local_state(obj, 40, &state) || ampr_u32(state.capacity) > APR_LOCAL_CAP ||
        (p ? (p->ticket || !apr_local_matches(p)) : (state.used || state.count))) {
        error = "unsupported command buffer state";
    } else if (!p && !(p = apr_local_find(0))) {
        error = "local command list slots exhausted";
    } else {
        if (!p->object) {
            p->buffer = ampr_u64(state.buffer);
            p->capacity = ampr_u32(state.capacity);
            p->used = p->count = p->cursor = p->ticket = 0;
            p->pending = p->running = false;
        }
        if (!apr_local_follows(p, step.kind)) {
            error = "unsupported command sequence";
        } else if ((step.kind == APR_READ && !apr_local_span(p, step.addr, step.value, RL_VM_W)) ||
                   (step.kind == APR_SIGNAL && !apr_local_span(p, step.addr, 8, RL_VM_RW))) {
            error = "invalid or overlapping command output";
        } else if (p->count == APR_LOCAL_STEPS || bytes > p->capacity - p->used) {
            full = true;
        } else {
            const uint32_t cursor[] = { ampr_u32(p->used + bytes), ampr_u32(p->count + 1) };
            if (!rl_orbis_read(p->buffer + p->used, p->saved + p->used, bytes) ||
                !rl_orbis_write(obj + offsetof(ampr_object, used), cursor, sizeof cursor)) {
                error = "command span or cursor became inaccessible";
            } else {
                p->object = obj;
                p->steps[p->count++] = step;
                p->used += bytes;
            }
        }
    }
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

static bool apr_local_ready(const apr_local_step *s)
{
    const uint32_t high = UINT32_C(0x80000000);
    const uint32_t value = apr_local_values[s->index] & s->mask, ref = (uint32_t)s->value & s->mask;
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

static const char *apr_local_preflight(const apr_local_list *p, uint64_t result, uint64_t id)
{
    if (!apr_local_matches(p))
        return "command cursor or backing bytes changed";
    if (p->count > 1 && p->steps[p->count - 1].kind == APR_WAIT)
        return "trailing counter wait";
    if ((result && ((result & 3) || result >= APR_LOCAL_CPU_END || !apr_local_span(p, result, 4, RL_VM_W))) ||
        (id && ((id & 3) || id >= APR_LOCAL_CPU_END || !apr_local_span(p, id, 4, RL_VM_W))) ||
        (result && id && overlap(result, 4, id, 4)))
        return "invalid or overlapping submit outputs";
    for (unsigned i = 0; i < p->count; ++i) {
        const apr_local_step *s = p->steps + i;
        if (!apr_local_enabled(apr_local_commands[s->kind]))
            return "command opt-in was removed";
        if (s->kind != APR_READ && s->kind != APR_SIGNAL)
            continue;
        const bool read = s->kind == APR_READ;
        const uint64_t len = read ? s->value : 8;
        if (!apr_local_span(p, s->addr, len, read ? RL_VM_W : RL_VM_RW) ||
            (result && overlap(s->addr, len, result, 4)) || (id && overlap(s->addr, len, id, 4)))
            return "invalid or overlapping command output";
        for (unsigned j = 0; j < i; ++j) {
            const apr_local_step *other = p->steps + j;
            if ((other->kind == APR_SIGNAL && overlap(s->addr, len, other->addr, 8)) ||
                (!read && other->kind == APR_READ && overlap(s->addr, len, other->addr, other->value)))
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
            break;
        case APR_WAIT:
            if (!apr_local_ready(s))
                return NULL;
            break;
        case APR_READ: {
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
            break;
        }
        case APR_SIGNAL:
            if (!apr_local_span(p, s->addr, 8, RL_VM_RW))
                return "signal became inaccessible";
            rl_cw_written(s->addr, 8);
            rl_stlr(rl_orbis_mem(), s->addr, 8, ampr_u64(s->value));
            rl_dirty_mark_vm(rl_orbis_vm(), s->addr, 8);
            break;
        }
    }
    p->pending = false;
    pthread_cond_broadcast(&apr_local_changed);
    return NULL;
}

static const char *apr_local_pump(void)
{
    uint32_t after = 0;
    for (;;) {
        apr_local_list *next = NULL;
        for (unsigned i = 0; i < APR_LOCAL_SLOTS; ++i) {
            apr_local_list *p = apr_local_lists + i;
            if (p->pending && !p->running && p->ticket > after && (!next || p->ticket < next->ticket))
                next = p;
        }
        if (!next)
            return NULL;
        const char *error = apr_local_preflight(next, 0, 0);
        if (!error)
            error = apr_local_advance(next);
        if (error)
            return error;
        after = next->pending ? next->ticket : 0;
    }
}

static uint64_t apr_local_submit(rl_orbis_call *k, const char *api, uint64_t result, uint64_t id, atomic_bool *logged)
{
    if (!apr_local_enabled(api) || (uint32_t)k->a[1] != 1)
        apr_stop(api, "unsupported submit or wait variant");
    pthread_mutex_lock(&apr_local_lock);
    apr_local_list *p = k->a[0] ? apr_local_find(k->a[0]) : NULL;
    const char *error = (apr_local_resetting || !p || p->ticket || apr_local_issued == UINT32_MAX) ? "no unsubmitted local command list" :
                        apr_local_preflight(p, result, id);
    if (!error) {
        const uint32_t ticket = apr_local_issued + 1, encoded = ampr_u32(ticket), zero = 0;
        if ((result && !rl_orbis_write(result, &zero, sizeof zero)) || (id && !rl_orbis_write(id, &encoded, sizeof encoded))) {
            error = "submit output became inaccessible";
        } else {
            apr_local_issued = p->ticket = ticket;
            p->pending = true;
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
        if (apr_local_lists[i].pending && apr_local_lists[i].ticket == ticket)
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

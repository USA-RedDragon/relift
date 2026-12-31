#define APR_LIST_TAG UINT32_C(0x41500000)

static bool apr_lists(void)
{
    if (!rl_orbis_local_control("AprReadList"))
        return false;
    static atomic_bool logged;
    if (!atomic_exchange(&logged, true))
        rl_log(RL_LOG_WARN, "orbis-assume", "AprReadList: LOCAL ONLY; private packed reads, inferred cursors and synchronous errors");
    return true;
}

static bool apr_list_state(uint64_t obj, ampr_object *s)
{
    if (!apr_lists() || !apr_range(obj, 40, RL_VM_RW) || !rl_orbis_read(obj, s, sizeof *s))
        return false;
    uint32_t tag, cap = ampr_u32(s->capacity), used = ampr_u32(s->used);
    uint64_t buf = ampr_u64(s->buffer);
    return !s->unknown && used >= 20 && used <= cap && !(used & 3) && apr_capacity(cap, used) && !(buf & 3) &&
           !overlap(obj, 40, buf, cap) && apr_range(buf, cap, RL_VM_RW) && rl_orbis_read(buf, &tag, 4) &&
           (ampr_u32(tag) & 0xffff0000u) == APR_LIST_TAG;
}

/** @brief A recorded read must reach apr_pack for its locked byte check, never a legacy append. */
static bool apr_read_state(uint64_t obj, ampr_object *s, bool *recorded)
{
    *recorded = false;
    if (!apr_strict)
        return rl_orbis_read(obj, s, sizeof *s);
    pthread_mutex_lock(&apr_local_lock);
    apr_packed_owner *o = apr_owner(obj);
    *recorded = o && o->list;
    const bool ok = !apr_local_resetting && rl_orbis_read(obj, s, sizeof *s) && (!o || !apr_packed_cursor(o, *s));
    pthread_mutex_unlock(&apr_local_lock);
    return ok;
}

static bool apr_signal_state(uint64_t obj, ampr_object *s, bool compact)
{
    if (!apr_strict)
        return apr_list_state(obj, s);
    pthread_mutex_lock(&apr_local_lock);
    apr_packed_owner *o = obj ? apr_owner(obj) : NULL;
    const bool packed = o && o->list;
    const bool valid = !apr_local_resetting && !apr_busy(o) &&
                       (!packed || (apr_local_state(obj, 40, s) && !apr_packed_match(o, *s)));
    if (valid && !packed && compact)
        apr_drop(o);
    pthread_mutex_unlock(&apr_local_lock);
    if (!valid)
        apr_stop("AprPackedWait", "busy or changed packed signal list");
    return packed;
}

static const char *apr_write_packet(uint64_t obj, ampr_object s, uint32_t *words, uint32_t bytes)
{
    const uint32_t used = ampr_u32(s.used), count = ampr_u32(s.count);
    uint8_t original[24];
    const uint64_t target = ampr_u64(s.buffer) + used;
    if (bytes > sizeof original || !rl_orbis_read(target, original, bytes))
        return "list record storage inaccessible";
    for (unsigned i = 0; i < bytes / 4; ++i)
        words[i] = ampr_u32(words[i]);
    uint32_t cursor[] = {ampr_u32(used + bytes), ampr_u32(count + 1)};
    if (!rl_orbis_write(target, words, bytes))
        return "cannot append list record";
    if (!rl_orbis_write(obj + offsetof(ampr_object, used), cursor, sizeof cursor)) {
        const bool restored = rl_orbis_write(target, original, bytes);
        return restored ? "cannot publish list cursor" : "cannot restore list record";
    }
    return NULL;
}

static uint64_t apr_pack(const char *api, uint64_t obj, ampr_object s, uint32_t *words, uint32_t bytes,
                         apr_local_step step, bool recorded)
{
    const uint32_t used = ampr_u32(s.used), cap = ampr_u32(s.capacity), count = ampr_u32(s.count);
    if (!recorded && !apr_strict) {
        if (used > cap || bytes > cap - used)
            return AMPR_EBUSY;
        if (count > used / 8 || (!count != !used))
            apr_stop(api, "invalid APR list count");
        const char *error = apr_write_packet(obj, s, words, bytes);
        if (error)
            apr_stop(api, error);
        return 0;
    }
    const char *error = NULL;
    bool full = false;
    pthread_mutex_lock(&apr_local_lock);
    apr_packed_owner *o = apr_owner(obj);
    ampr_object current;
    if (!apr_strict || !apr_local_enabled("AprPackedWait") || !apr_lists() || !apr_local_enabled(api) || apr_local_resetting || !o ||
        !apr_local_state(obj, 40, &current) || memcmp(&current, &s, sizeof s) || apr_storage_busy(obj, o->buffer, o->capacity)) {
        error = "packed builder: missing or changed attachment";
    } else if (o->list && o->list->submitted) {
        error = "packed builder: already submitted";
    } else if (apr_packed_match(o, current)) {
        error = "packed builder: changed cursor or bytes";
    } else if (!count && step.kind != APR_READ) {
        error = "packed builder: signal without reads";
    } else if (step.kind == APR_READ && (!rl_orbis_apr_file_known(step.index) ||
               (count && o->list->steps[count - 1].kind != APR_READ))) {
        error = "packed builder: invalid read sequence";
    } else if (bytes > cap - used) {
        full = true;
    } else if (!o->list && !(o->list = calloc(1, sizeof *o->list))) {
        error = "packed builder: list allocation failed";
    } else if (!apr_list_reserve(o->list, bytes)) {
        error = "packed builder: list allocation failed";
    } else {
        apr_local_list *p = o->list;
        p->object = obj;
        p->buffer = o->buffer;
        p->capacity = cap;
        error = apr_write_packet(obj, current, words, bytes);
        if (!error) {
            memcpy(p->saved + used, words, bytes);
            p->steps[p->count++] = step;
            p->used += bytes;
        }
    }
    pthread_mutex_unlock(&apr_local_lock);
    if (error)
        apr_stop(api, error);
    return full ? AMPR_EBUSY : 0;
}

static uint64_t apr_signal(const char *api, rl_orbis_call *k, ampr_object s, bool completion)
{
    uint64_t obj = k->a[0], dst = k->a[1], value = k->a[2];
    if ((!completion && (uint32_t)k->a[3]) || dst >> 48 || (dst & 7) || !apr_range(dst, 8, RL_VM_RW) ||
        overlap(dst, 8, obj, 40) || overlap(dst, 8, ampr_u64(s.buffer), ampr_u32(s.capacity)))
        apr_stop(api, "invalid packed list signal");
    uint32_t kind = value <= 3 ? (uint32_t)value : value <= UINT32_MAX ? 4 : 5;
    uint32_t words[] = {((0xd000u + kind) << 16) | (uint32_t)(dst >> 32), (uint32_t)dst,
                        (uint32_t)value, (uint32_t)(value >> 32)};
    const apr_local_step step = { .kind = completion ? APR_COMPLETE : APR_SIGNAL, .addr = dst, .value = value };
    return apr_pack(api, obj, s, words, kind < 4 ? 8 : kind == 4 ? 12 : 16, step, false);
}

typedef struct apr_step {
    uint64_t dst, len, offset;
    uint32_t id;
} apr_step;

static uint64_t apr_plain_locked(const char *api, apr_packed_owner *o)
{
    const char *error = NULL;
    uint64_t result = 0;
    apr_local_list *p = o ? o->list : NULL;
    if (apr_local_resetting || !p || !p->count) {
        error = "packed plain submit: no producer";
    } else if (p->submitted) {
        error = "packed plain submit: already submitted";
    } else if (apr_local_order == UINT64_MAX) {
        error = "packed plain submit: order exhausted";
    } else if (!apr_local_enabled(api) || o->stale) {
        error = "packed plain submit: disabled or stale";
    } else {
        error = apr_local_preflight(p, 0, 0);
        if (error) {
            o->stale = true;
        } else {
            p->order = ++apr_local_order;
            p->submitted = true;
            error = apr_local_advance(p);
            if (error) {
                rl_log(RL_LOG_WARN, "orbis-apr", "%s: %s; no completion", api, error);
                result = !strcmp(error, "short read") ? UINT32_C(0x8191203a) : UINT32_C(0x80020005);
            }
        }
    }
    pthread_mutex_unlock(&apr_local_lock);
    if (error && !result)
        apr_stop(api, error);
    return result;
}

static uint64_t apr_replay(const char *api, uint64_t obj, ampr_object s)
{
    uint32_t used = ampr_u32(s.used), count = ampr_u32(s.count), reads = 0, writes = 0, pos = 0;
    uint64_t buf = ampr_u64(s.buffer);
    if (!count || count > used / 8)
        apr_stop(api, "invalid list count");
    apr_step *ops = calloc(count, sizeof *ops);
    if (!ops)
        apr_stop(api, "list snapshot allocation failed");
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t w[6] = {0};
        if (pos > used || used - pos < 8 || !rl_orbis_read(buf + pos, w, used - pos < sizeof w ? used - pos : sizeof w))
            goto invalid;
        for (unsigned j = 0; j < 6; ++j)
            w[j] = ampr_u32(w[j]);
        apr_step *p = &ops[i];
        uint32_t bytes;
        if ((w[0] & 0xffff0000u) == APR_LIST_TAG) {
            if (writes || (w[0] & 0x7e00u))
                goto invalid;
            bytes = w[0] & 0x8000u ? 24 : 20;
            p->id = w[0] & 511;
            p->dst = w[1] | (uint64_t)w[2] << 32;
            p->len = w[3];
            p->offset = w[4] | (bytes == 24 ? (uint64_t)w[5] << 32 : 0);
            if (!rl_orbis_apr_file_known(p->id) || !p->len || p->offset > INT64_MAX - p->len ||
                !apr_range(p->dst, p->len, RL_VM_W))
                goto invalid;
            ++reads;
        } else {
            uint32_t kind = (w[0] >> 16) - 0xd000u;
            if (kind > 5 || !reads)
                goto invalid;
            bytes = kind < 4 ? 8 : kind == 4 ? 12 : 16;
            p->dst = w[1] | (uint64_t)(w[0] & 65535) << 32;
            p->len = 8;
            p->offset = kind < 4 ? kind : w[2] | (kind == 5 ? (uint64_t)w[3] << 32 : 0);
            if ((p->dst & 7) || !apr_range(p->dst, 8, RL_VM_RW))
                goto invalid;
            for (uint32_t j = 0; j < reads; ++j)
                if (overlap(p->dst, 8, ops[j].dst, ops[j].len))
                    goto invalid;
            ++writes;
        }
        if (bytes > used - pos || overlap(p->dst, p->len, obj, 40) || overlap(p->dst, p->len, buf, ampr_u32(s.capacity)))
            goto invalid;
        pos += bytes;
    }
    if (pos != used)
        goto invalid;
    for (uint32_t i = 0; i < reads; ++i) {
        apr_step p = ops[i];
        const char *error = rl_orbis_apr_read_file(p.id, p.dst, p.len, p.offset);
        if (error) {
            free(ops);
            rl_log(RL_LOG_WARN, "orbis-apr", "%s: read %u of %u: %s; no completion", api, i + 1, reads, error);
            return !strcmp(error, "short read") ? UINT32_C(0x8191203a) : UINT32_C(0x80020005);
        }
    }
    for (uint32_t i = reads; i < count; ++i) {
        uint64_t dst = ops[i].dst;
        if (!apr_range(dst, 8, RL_VM_RW))
            goto invalid;
        rl_fast_writer_notice(dst, 8, "history APR list");
        rl_cw_written(dst, 8);
        rl_stlr(rl_orbis_mem(), dst, 8, ampr_u64(ops[i].offset));
        rl_dirty_mark_vm(rl_orbis_vm(), dst, 8);
    }
    free(ops);
    return 0;
invalid:
    free(ops);
    rl_orbis_stop("orbis-apr", "%s: unsupported list; reads=%u completions=%u used=%u count=%u", api, reads, writes, used, count);
}

typedef struct apr_packed_owner {
    uint64_t object, buffer;
    uint32_t capacity;
    bool shortcut, stale;
    apr_local_list *list;
} apr_packed_owner;

static apr_packed_owner apr_packed_owners[1024];
static atomic_bool apr_strict;

static apr_packed_owner *apr_owner(uint64_t obj)
{
    for (size_t i = 0; i < sizeof apr_packed_owners / sizeof *apr_packed_owners; ++i)
        if (apr_packed_owners[i].object == obj)
            return apr_packed_owners + i;
    return NULL;
}

static void apr_list_release(apr_local_list *p)
{
    free(p->steps);
    free(p->saved);
    *p = (apr_local_list){0};
}

static void apr_list_free(apr_local_list *p)
{
    if (p)
        apr_list_release(p);
    free(p);
}

static void apr_list_move(apr_local_list *to, apr_local_list *from)
{
    apr_list_release(to);
    *to = *from;
    from->steps = NULL;
    from->saved = NULL;
}

/** @brief Room for one more command of the given size, which fits the guest capacity. */
static bool apr_list_reserve(apr_local_list *p, uint32_t bytes)
{
    if (p->count == p->step_room) {
        const uint32_t room = p->step_room ? 2 * p->step_room : 16;
        apr_local_step *steps = realloc(p->steps, room * sizeof *steps);
        if (!steps)
            return false;
        p->steps = steps;
        p->step_room = room;
    }
    if (bytes > p->saved_room - p->used) {
        uint32_t room = p->saved_room ? p->saved_room : 256;
        while (bytes > room - p->used)
            room *= 2;
        uint8_t *saved = realloc(p->saved, room);
        if (!saved)
            return false;
        p->saved = saved;
        p->saved_room = room;
    }
    return true;
}

static void apr_drop(apr_packed_owner *owner)
{
    if (owner) {
        apr_list_free(owner->list);
        *owner = (apr_packed_owner){0};
    }
}

static bool apr_busy(const apr_packed_owner *owner)
{
    return owner && owner->list && (owner->list->pending || owner->list->running);
}

static void apr_packed_clear(void)
{
    if (apr_strict)
        for (size_t i = 0; i < sizeof apr_packed_owners / sizeof *apr_packed_owners; ++i)
            apr_drop(apr_packed_owners + i);
}

static bool apr_capacity(uint32_t cap, size_t need);
static bool apr_lists(void);
static const char *apr_local_preflight(apr_local_list *p, uint64_t result, uint64_t id);

static bool apr_leading_read(const apr_local_list *p)
{
    return p->count && p->steps[0].kind == APR_READ;
}

static bool apr_in_read(const apr_local_list *p, uint64_t addr, uint64_t len)
{
    if (!p || !p->running)
        return false;
    const apr_local_step *s = p->steps + p->cursor;
    return overlap(addr, len, s->addr, s->value);
}

typedef enum apr_peer_action { APR_BUSY_ONLY, APR_ANY_OWNER, APR_RETIRE_IDLE } apr_peer_action;

static bool apr_hits(uint64_t addr, uint64_t len, uint64_t obj, uint64_t buf, uint32_t cap)
{
    return overlap(addr, len, obj, 40) || overlap(addr, len, buf, cap);
}

static bool apr_peers(uint64_t obj, uint64_t addr, uint64_t len, apr_peer_action action)
{
    for (size_t i = 0; i < sizeof apr_packed_owners / sizeof *apr_packed_owners; ++i) {
        apr_packed_owner *o = apr_packed_owners + i;
        if (!o->object || o->object == obj)
            continue;
        if (apr_in_read(o->list, addr, len))
            return true;
        if (apr_hits(addr, len, o->object, o->buffer, o->capacity)) {
            if (apr_busy(o) || action == APR_ANY_OWNER)
                return true;
            if (action == APR_RETIRE_IDLE)
                apr_drop(o);
        }
    }
    for (unsigned i = 0; i < APR_LOCAL_SLOTS; ++i) {
        apr_local_list *p = apr_local_lists + i;
        if (!p->object || p->object == obj)
            continue;
        if (apr_in_read(p, addr, len))
            return true;
        if (apr_hits(addr, len, p->object, p->buffer, p->capacity)) {
            if (p->pending || p->running || action == APR_ANY_OWNER)
                return true;
            if (action == APR_RETIRE_IDLE)
                p->object = 0;
        }
    }
    return false;
}

static bool apr_peer(uint64_t obj, uint64_t addr, uint64_t len)
{
    return apr_peers(obj, addr, len, APR_BUSY_ONLY);
}

static bool apr_storage_busy(uint64_t obj, uint64_t buf, uint32_t cap)
{
    return apr_peer(obj, obj, 40) || apr_peer(obj, buf, cap);
}

static void apr_claim(uint64_t obj, uint64_t buf, uint32_t cap)
{
    apr_peers(obj, obj, 40, APR_RETIRE_IDLE);
    apr_peers(obj, buf, cap, APR_RETIRE_IDLE);
}

static apr_packed_owner *apr_available_owner(uint64_t obj, uint64_t buf, uint32_t cap)
{
    apr_packed_owner *oldest = NULL;
    for (size_t i = 0; i < sizeof apr_packed_owners / sizeof *apr_packed_owners; ++i) {
        apr_packed_owner *o = apr_packed_owners + i;
        if (apr_busy(o))
            continue;
        if (!o->object || apr_hits(o->object, 40, obj, buf, cap) || apr_hits(o->buffer, o->capacity, obj, buf, cap))
            return o;
        if (o->list && o->list->submitted && (!oldest || o->list->order < oldest->list->order))
            oldest = o;
    }
    return oldest;
}

static apr_local_list *apr_available_slot(uint64_t obj, uint64_t buf, uint32_t cap)
{
    apr_local_list *oldest = NULL;
    for (unsigned i = 0; i < APR_LOCAL_SLOTS; ++i) {
        apr_local_list *p = apr_local_lists + i;
        if (p->pending || p->running)
            continue;
        if (!p->object || apr_hits(p->object, 40, obj, buf, cap) || apr_hits(p->buffer, p->capacity, obj, buf, cap))
            return p;
        if (p->submitted && (!oldest || p->order < oldest->order))
            oldest = p;
    }
    return oldest;
}

static void apr_attach(apr_packed_owner *o, uint64_t obj, uint64_t buf, uint32_t cap)
{
    apr_claim(obj, buf, cap);
    apr_drop(o);
    *o = (apr_packed_owner){ .object = obj, .buffer = buf, .capacity = cap };
}

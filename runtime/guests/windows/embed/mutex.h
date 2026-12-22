enum { WIN_MUTEX_BASE = 0x7ff80000 };

static struct win_mutex *win_mutex_lookup(rl_ctx *c, uint8_t *mem, uint64_t h)
{
    embed_image *im = c->thread->image;
    uint64_t index = h - WIN_MUTEX_BASE;
    if (index < COUNT(im->mutex_handles) && im->mutex_handles[index])
        return im->mutex_handles[index];
    set_error(c, mem, 6);
    return NULL;
}

SVC(svc_kernel32_CreateMutexA)
{
    embed_image *im = c->thread->image;
    uint64_t name = A(2);
    RET(0);
    if (A(0)) {
        set_error(c, mem, 50);
        return;
    }
    size_t n = name ? guest_strlen(c, mem, name, sizeof im->mutexes[0].name) : 0;
    if (c->pend.kind != RL_PEND_NONE)
        return;
    if (n >= sizeof im->mutexes[0].name) {
        set_error(c, mem, 123);
        return;
    }
    size_t slot = 0;
    while (slot < COUNT(im->mutex_handles) && im->mutex_handles[slot])
        ++slot;
    struct win_mutex *m = NULL;
    for (size_t i = 0; i < COUNT(im->mutexes); ++i) {
        struct win_mutex *candidate = &im->mutexes[i];
        if (!candidate->refs)
            m = candidate;
        else if (n && !strcmp(candidate->name, (const char *)mem + name)) {
            m = candidate;
            break;
        }
    }
    if (!m || slot == COUNT(im->mutex_handles)) {
        set_error(c, mem, 8);
        return;
    }
    set_error(c, mem, m->refs ? 183 : 0);
    if (!m->refs) {
        memset(m, 0, sizeof *m);
        if (n)
            memcpy(m->name, mem + name, n);
        if ((uint32_t)A(1)) {
            m->owner = svc_thread_id();
            m->depth = 1;
        }
    }
    ++m->refs;
    im->mutex_handles[slot] = m;
    RET(WIN_MUTEX_BASE + slot);
}

SVC(svc_kernel32_ReleaseMutex)
{
    struct win_mutex *m = win_mutex_lookup(c, mem, A(0));
    RET(0);
    if (!m)
        return;
    if (m->owner != svc_thread_id()) {
        set_error(c, mem, 288);
        return;
    }
    if (!--m->depth)
        m->owner = 0;
    RET(1);
}

SVC(svc_kernel32_WaitForSingleObject)
{
    struct win_mutex *m = win_mutex_lookup(c, mem, A(0));
    RET(UINT32_MAX);
    if (!m)
        return;
    uint32_t owner = svc_thread_id();
    if (m->owner && m->owner != owner) {
        if ((uint32_t)A(1))
            embed_fault(c, BUSY);
        else
            RET(258);
        return;
    }
    if (m->depth == UINT32_MAX) {
        embed_fault(c, RESOURCE);
        return;
    }
    m->owner = owner;
    ++m->depth;
    RET(0);
}

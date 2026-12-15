/* Loader notifications: TLS callbacks, then the entry, for every reason
 * (process attach 1, detach 0; thread attach 2, detach 3). A thread attaches
 * at its first call; the opening thread gets only the process attach. */
enum { EMBED_PROCESS_DETACH, EMBED_PROCESS_ATTACH, EMBED_THREAD_ATTACH, EMBED_THREAD_DETACH };
#define EMBED_THREAD_EVENTS 1
enum { REFUSED = -1 };

static int notify(embed_owner *a, unsigned depth, uint64_t reason, embed_host host)
{
    uint64_t accepted = 1;
    for (const uint64_t *cb = init; *cb; ++cb) {
        int rc = activate(a, depth, *cb, (uint64_t[12]){segments[0].lo, reason, 0}, NULL, 0, &accepted, host);
        if (rc)
            return rc;
    }
    if (entry) {
        int rc = activate(a, depth, entry, (uint64_t[12]){segments[0].lo, reason, 0}, NULL, 0, &accepted, host);
        if (rc)
            return rc;
        if (reason == EMBED_PROCESS_ATTACH && !(uint32_t)accepted)
            return REFUSED;
    }
    if (reason == EMBED_THREAD_DETACH || reason == EMBED_PROCESS_DETACH) {
        for (unsigned i = 1; i < COUNT(a->image.fls_used); ++i) {
            uint64_t cb = a->image.fls_callbacks[i], value = a->image.fls_values[a->slot][i];
            a->image.fls_values[a->slot][i] = 0;
            if (cb && value) {
                int rc = activate(a, depth, cb, (uint64_t[12]){value}, NULL, 0, &accepted, host);
                if (rc)
                    return rc;
            }
        }
    }
    return SUCCESS;
}

static int hooks(embed_owner *a, const uint64_t *list, embed_host host)
{
    if (list == fini)
        return notify(a, 0, EMBED_PROCESS_DETACH, host);
    int rc = notify(a, 0, EMBED_PROCESS_ATTACH, host);
    if (rc == REFUSED) {
        notify(a, 0, EMBED_PROCESS_DETACH, host);
        rc = GUEST;
    }
    return rc;
}

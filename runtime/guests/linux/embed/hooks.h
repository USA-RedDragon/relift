static int hooks(embed_owner *a, const uint64_t *list, embed_host host)
{
    uint64_t ignored;
#ifdef EMBED_SYSV
    int closing = list == fini;
#endif
    for (; *list; ++list) {
        int rc = activate(a, 0, *list, (uint64_t[12]){0}, NULL, 0, &ignored, host);
        if (rc)
            return rc;
    }
#ifdef EMBED_SYSV
    if (closing) {
        while (a->image.exits) {
            struct sysv_exit e = sysv_pop(&a->image.exits);
            int rc = activate(a, 0, e.pc, (uint64_t[12]){e.arg}, NULL, 0, &ignored, host);
            if (rc)
                return rc;
        }
    }
#endif
    return SUCCESS;
}

static int hooks(embed_owner *a, const uint64_t *list, embed_host host)
{
    uint64_t ignored;
    for (; *list; ++list) {
        int rc = activate(a, 0, *list, (uint64_t[8]){0}, NULL, 0, &ignored, host);
        if (rc)
            return rc;
    }
    return SUCCESS;
}


static int hooks(embed_owner *a, const uint64_t *list, embed_host host)
{
    if (!*list)
        return SUCCESS;
    uint64_t accepted;
    int rc = activate(a, 0, *list, (uint64_t[8]){segments[0].lo, list == init, 0}, NULL, 0, &accepted, host);
    if (!rc && list == init && !(uint32_t)accepted)
        return GUEST;
    return rc;
}

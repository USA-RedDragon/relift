#include "json_view.h"
#include "textentry_int.h"

enum { TROPHY_LIMIT = 1024, TROPHY_JSON_LIMIT = 1024 * 1024 };

struct rl_orbis_trophy_catalog {
    char communication[64], version[32], revision[24];
    size_t count;
    struct {
        uint32_t id, platinum;
        char spelling[11], grade[16];
        bool hidden;
    } entries[TROPHY_LIMIT];
};

static fs_handle trophy_child(fs_handle parent, size_t digits)
{
    fs_iter it;
    if (fs_iter_start(parent, &it))
        return FS_HANDLE_INVALID;
    char name[FS_GUEST_PATH + 1];
    fs_handle result = FS_HANDLE_INVALID;
    int rc;
    while ((rc = fs_iter_next(parent, &it, name)) > 0) {
        if (strncmp(name, "trophy", 6) || strlen(name) != 6 + digits || strspn(name + 6, "0123456789") != digits)
            continue;
        if (result != FS_HANDLE_INVALID || (result = fs_host_directory(parent, name)) == FS_HANDLE_INVALID)
            break;
    }
    fs_iter_end(&it);
    if (rc && result != FS_HANDLE_INVALID) {
        fs_host_close(result);
        return FS_HANDLE_INVALID;
    }
    return result;
}

static bool trophy_token(rl_json_view value, char *text, size_t cap)
{
    if (value.size < 3 || value.size - 2 >= cap || value.data[0] != '"')
        return false;
    memcpy(text, value.data + 1, value.size - 2);
    text[value.size - 2] = 0;
    return strspn(text, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-") == value.size - 2;
}

static bool trophy_id(rl_json_view field, uint32_t *value)
{
    if (field.size < 3 || field.size > 12 || field.data[0] != '"')
        return false;
    uint64_t id = 0;
    for (size_t i = 1; i < field.size - 1; ++i) {
        unsigned digit = (unsigned)(field.data[i] - '0');
        if (digit > 9)
            return false;
        id = id * 10 + digit;
    }
    *value = (uint32_t)id;
    return id <= INT32_MAX;
}

static bool trophy_bool(rl_json_view v)
{
    return !v.data || (v.size == 4 && !memcmp(v.data, "true", 4)) || (v.size == 5 && !memcmp(v.data, "false", 5));
}

static bool trophy_condition(rl_json_view condition)
{
    if (!condition.data)
        return true;
    if (!rl_json_get(condition, NULL).data || !trophy_bool(rl_json_get(condition, "progressive")))
        return false;
    const char *strings[] = { "comparator", "targetValue", "udsStatId" };
    for (size_t i = 0; i < sizeof strings / sizeof *strings; ++i) {
        rl_json_view v = rl_json_get(condition, strings[i]);
        if (v.data && v.data[0] != '"')
            return false;
    }
    rl_json_view locations = rl_json_get(condition, "locations"), location;
    if (!locations.data)
        return true;
    int rc;
    while ((rc = rl_json_next(&locations, &location)) > 0) {
        rl_json_view type = rl_json_get(location, "unlockType"), platforms = rl_json_get(location, "platform"), platform;
        if (!rl_json_get(location, NULL).data || (type.data && type.data[0] != '"'))
            return false;
        if (platforms.data) {
            int next;
            while ((next = rl_json_next(&platforms, &platform)) > 0)
                if (platform.data[0] != '"')
                    return false;
            if (next < 0)
                return false;
        }
    }
    return !rc;
}

static bool trophy_header(struct rl_orbis_trophy_catalog *set, rl_json_view doc, bool config)
{
    rl_json_view version = rl_json_get(doc, "trophySetVersion"), revision = rl_json_get(doc, "trophyDefinitionRevision");
    char comm[sizeof set->communication], ver[sizeof set->version], rev[sizeof set->revision];
    if (!trophy_token(rl_json_get(doc, "trophyNpCommId"), comm, sizeof comm) ||
        version.size < 3 || version.size - 2 >= sizeof ver || version.data[0] != '"' ||
        !revision.size || revision.size >= sizeof rev)
        return false;
    memcpy(ver, version.data + 1, version.size - 2);
    ver[version.size - 2] = 0;
    memcpy(rev, revision.data, revision.size);
    rev[revision.size] = 0;
    if (strspn(ver, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.-") != version.size - 2 ||
        strspn(rev, "0123456789") != revision.size)
        return false;
    if (config) {
        strcpy(set->communication, comm);
        strcpy(set->version, ver);
        strcpy(set->revision, rev);
    }
    return !strcmp(set->communication, comm) && !strcmp(set->version, ver) && !strcmp(set->revision, rev);
}

static bool trophy_parse(struct rl_orbis_trophy_catalog *set, rl_json_view doc, bool config)
{
    if (!trophy_header(set, doc, config))
        return false;
    rl_json_view list = config ? rl_json_get(doc, "trophies") :
                               rl_json_get(rl_json_get(doc, "metadata"), "trophyMetadata");
    bool seen[TROPHY_LIMIT] = {0};
    size_t count = 0;
    rl_json_view item;
    int rc;
    while ((rc = rl_json_next(&list, &item)) > 0) {
        rl_json_view field = rl_json_get(item, "id");
        uint32_t id;
        if (count == TROPHY_LIMIT || !trophy_id(field, &id))
            return false;
        size_t pos = 0;
        while (pos < set->count && set->entries[pos].id != id)
            ++pos;
        if (config) {
            if (pos != set->count || !trophy_token(rl_json_get(item, "grade"), set->entries[pos].grade,
                                                    sizeof set->entries[pos].grade))
                return false;
            rl_json_view hidden = rl_json_get(item, "hidden");
            rl_json_view platinum = rl_json_get(item, "platinumTrophyId");
            uint32_t target = UINT32_MAX;
            if (!trophy_bool(hidden) || !trophy_bool(rl_json_get(item, "hasReward")) ||
                (platinum.data && (!trophy_id(platinum, &target) || target == id)) ||
                !trophy_condition(rl_json_get(item, "unlockCondition")))
                return false;
            set->entries[pos].id = id;
            memcpy(set->entries[pos].spelling, field.data + 1, field.size - 2);
            set->entries[pos].platinum = target;
            set->entries[pos].hidden = hidden.size == 4;
            ++set->count;
        } else if (pos == set->count || seen[pos]) {
            return false;
        }
        seen[pos] = true;
        ++count;
    }
    for (size_t i = 0; config && i < count; ++i) {
        uint32_t target = set->entries[i].platinum;
        size_t j = 0;
        while (j < count && set->entries[j].id != target)
            ++j;
        if (target != UINT32_MAX && j == count)
            return false;
    }
    return !rc && count && count == set->count;
}

static bool trophy_file(fs_handle dir, const char *name, struct rl_orbis_trophy_catalog *set, bool config)
{
    fs_entry entry;
    if (fs_host_stat(dir, name, &entry) || !entry.regular || entry.link || !entry.size || entry.size > TROPHY_JSON_LIMIT)
        return false;
    int fd = fs_host_file(dir, name, O_RDONLY);
    if (fd < 0)
        return false;
    FILE *f = fdopen(fd, "rb");
    if (!f) {
        apr_close(fd);
        return false;
    }
    size_t n = (size_t)entry.size;
    char *text = malloc(n);
    bool ok = text && fread(text, 1, n, f) == n && fgetc(f) == EOF && !ferror(f);
    if (fclose(f))
        ok = false;
    for (size_t i = 0; ok && i < n;) {
        size_t bytes = rl_te_utf8(text + i, n - i, NULL);
        ok = bytes != 0;
        i += bytes;
    }
    ok = ok && trophy_parse(set, (rl_json_view){text, n}, config);
    free(text);
    return ok;
}

static bool trophy_languages(fs_handle dir, struct rl_orbis_trophy_catalog *set)
{
    fs_iter it;
    if (fs_iter_start(dir, &it))
        return false;
    char name[FS_GUEST_PATH + 1];
    unsigned count = 0;
    int rc;
    while ((rc = fs_iter_next(dir, &it, name)) > 0) {
        size_t n = strlen(name);
        if (n < 5 || strcmp(name + n - 5, ".json") || !strcmp(name, "tropconf.json"))
            continue;
        if (n <= 14 || strncmp(name, "tropmeta_", 9) || strpbrk(name, "\\:") || ++count > 64 ||
            !trophy_file(dir, name, set, false))
            break;
    }
    fs_iter_end(&it);
    return !rc && count;
}

struct rl_orbis_trophy_catalog *rl_orbis_trophy_load(const char **reason)
{
    *reason = "missing or ambiguous local trophy directory";
    pthread_mutex_lock(&g_mount_lock);
    fs_handle dir = g_root == FS_HANDLE_INVALID ? FS_HANDLE_INVALID : fs_host_directory(g_root, "sce_sys");
    pthread_mutex_unlock(&g_mount_lock);
    for (size_t digits = 1; digits <= 2 && dir != FS_HANDLE_INVALID; ++digits) {
        fs_handle child = trophy_child(dir, digits);
        fs_host_close(dir);
        dir = child;
    }
    if (dir == FS_HANDLE_INVALID)
        return NULL;
    struct rl_orbis_trophy_catalog *set = calloc(1, sizeof *set);
    *reason = "missing or invalid local trophy definitions";
    bool ok = set && trophy_file(dir, "tropconf.json", set, true);
    if (ok) {
        *reason = "missing or inconsistent local trophy metadata";
        ok = trophy_languages(dir, set);
    }
    fs_host_close(dir);
    if (!ok) {
        free(set);
        return NULL;
    }
    return set;
}

static char download_id[10];
static bool download_enabled;
static uint64_t download_mib;
static bool download_space_announced;
static fs_handle temp_root = FS_HANDLE_INVALID;
static fs_handle download_root = FS_HANDLE_INVALID;
static bool download_announced;

void rl_orbis_download_mount_configure(const char *title_id, uint64_t declared_size)
{
    pthread_mutex_lock(&g_mount_lock);
    if (download_root != FS_HANDLE_INVALID) {
        fs_host_close(download_root);
        download_root = FS_HANDLE_INVALID;
    }
    if (temp_root != FS_HANDLE_INVALID) {
        fs_host_close(temp_root);
        temp_root = FS_HANDLE_INVALID;
    }
    download_enabled = declared_size != 0;
    download_mib = declared_size;
    download_space_announced = false;
    download_announced = false;
    download_id[0] = 0;
    if (title_id && strlen(title_id) == sizeof download_id - 1 &&
        strspn(title_id, "ABCDEFGHIJKLMNOPQRSTUVWXYZ") == 4 && strspn(title_id + 4, "0123456789") == 5)
        memcpy(download_id, title_id, sizeof download_id);
    pthread_mutex_unlock(&g_mount_lock);
}

static bool download_same_directory(fs_handle a, fs_handle b)
{
    if (b == FS_HANDLE_INVALID)
        return false;
#ifdef _WIN32
    BY_HANDLE_FILE_INFORMATION x, y;
    return !GetFileInformationByHandle(a, &x) || !GetFileInformationByHandle(b, &y) ||
           (x.dwVolumeSerialNumber == y.dwVolumeSerialNumber &&
            x.nFileIndexHigh == y.nFileIndexHigh && x.nFileIndexLow == y.nFileIndexLow);
#else
    struct stat x, y;
    return fstat(a, &x) || fstat(b, &y) || (x.st_dev == y.st_dev && x.st_ino == y.st_ino);
#endif
}

static size_t download_volume_length(const char *path)
{
#ifdef _WIN32
    return ((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z')) &&
           path[1] == ':' && (path[2] == '/' || path[2] == '\\') ? 3 : 0;
#else
    return path[0] == '/' ? 1 : 0;
#endif
}

static bool download_outside_program(fs_handle base)
{
    if (g_root == FS_HANDLE_INVALID)
        return true;
#ifdef _WIN32
    wchar_t app[PATH_BYTES], path[PATH_BYTES];
    DWORD a = GetFinalPathNameByHandleW(g_root, app, PATH_BYTES, VOLUME_NAME_NT);
    DWORD n = GetFinalPathNameByHandleW(base, path, PATH_BYTES, VOLUME_NAME_NT);
    if (!a || a >= PATH_BYTES || !n || n >= PATH_BYTES)
        return false;
    if (app[a - 1] == L'\\')
        a--;
    if (n < a || (path[a] && path[a] != L'\\'))
        return true;
    int order = CompareStringOrdinal(app, (int)a, path, (int)a, TRUE);
    return order == CSTR_LESS_THAN || order == CSTR_GREATER_THAN;
#else
    struct stat app, here, above;
    if (fstat(g_root, &app))
        return false;
    fs_handle dir = fs_host_directory(base, ".");
    while (dir != FS_HANDLE_INVALID) {
        if (fstat(dir, &here) || (here.st_dev == app.st_dev && here.st_ino == app.st_ino)) {
            fs_host_close(dir);
            return false;
        }
        fs_handle parent = fs_host_directory(dir, "..");
        fs_host_close(dir);
        if (parent == FS_HANDLE_INVALID)
            return false;
        if (fstat(parent, &above)) {
            fs_host_close(parent);
            return false;
        }
        if (here.st_dev == above.st_dev && here.st_ino == above.st_ino) {
            fs_host_close(parent);
            return true;
        }
        dir = parent;
    }
    return false;
#endif
}

static fs_handle download_pin_host_base(char *path, char *volume, char **tail)
{
    for (;;) {
        char saved = **tail;
        **tail = 0;
        fs_handle dir = fs_host_user_base(path);
        int error = errno;
        **tail = saved;
        if (dir != FS_HANDLE_INVALID) {
            if (download_outside_program(dir))
                return dir;
            fs_host_close(dir);
            errno = EACCES;
            return FS_HANDLE_INVALID;
        }
        if (error != ENOENT || *tail == volume) {
            errno = error;
            return FS_HANDLE_INVALID;
        }
        do {
            --*tail;
        } while (*tail > volume && **tail != '/');
    }
}

static fs_handle download_open_mode(const char *mount, bool *missing)
{
    char key[sizeof download_id + 4], path[PATH_BYTES], full[PATH_BYTES];
    bool default_base = !*rl_setting_str("save.dir");
    snprintf(key, sizeof key, "ps5-%s", download_id);
    if (!rl_file_save_path(path, sizeof path, key, "")) {
        errno = ENAMETOOLONG;
        return FS_HANDLE_INVALID;
    }
    if (!download_volume_length(path) && default_base) {
        char user[PATH_BYTES];
        if (!rl_settings_user_dir(user, sizeof user, "relift") ||
            snprintf(path, sizeof path, "%s/save/%s", user, key) >= (int)sizeof path) {
            errno = ENAMETOOLONG;
            return FS_HANDLE_INVALID;
        }
    }
    if (!rl_file_save_path_in(full, sizeof full, path, mount)) {
        errno = ENAMETOOLONG;
        return FS_HANDLE_INVALID;
    }
#ifdef _WIN32
    for (char *p = full; *p; p++)
        if (*p == '\\')
            *p = '/';
#endif
    size_t volume = download_volume_length(full);
    if (!volume) {
        errno = EACCES;
        return FS_HANDLE_INVALID;
    }
    char *tail = full + strlen(full) - (strlen(mount) + 1) - strlen(key);
    if (default_base)
        tail -= sizeof "save/" - 1;
    if (tail > full + volume)
        tail--;
    fs_handle cur = download_pin_host_base(full, full + volume, &tail);
    for (char *p = tail; cur != FS_HANDLE_INVALID;) {
        if (download_same_directory(cur, g_root)) {
            fs_host_close(cur);
            errno = EACCES;
            return FS_HANDLE_INVALID;
        }
        p += strspn(p, "/");
        if (!*p)
            break;
        char *end = p + strcspn(p, "/");
        bool more = *end != 0;
        *end = 0;
        if (!strcmp(p, ".") || !strcmp(p, "..") || strpbrk(p, "\\:") || strlen(p) > FS_GUEST_PATH) {
            fs_host_close(cur);
            errno = EACCES;
            return FS_HANDLE_INVALID;
        }
        fs_handle next = fs_host_directory(cur, p);
        if (missing && next == FS_HANDLE_INVALID && errno == ENOENT)
            *missing = p >= full + strlen(path) - strlen(key);
        if (!missing && next == FS_HANDLE_INVALID && errno == ENOENT) {
#ifdef _WIN32
            int rc = fs_win_mkdir(cur, p, FILE_WRITE_THROUGH);
#else
            int rc = fs_host_mkdir(cur, p);
#endif
            if (!rc || errno == EEXIST)
                next = fs_host_directory(cur, p);
        }
        int error = errno;
        fs_host_close(cur);
        errno = error;
        cur = next;
        p = end + more;
    }
    return cur;
}

static fs_handle download_open_root(const char *mount)
{
    return download_open_mode(mount, NULL);
}

static bool save_memory_sync_path(fs_handle base)
{
#ifdef _WIN32
    return fs_win_sync_directory(base) == 0;
#else
    fs_handle dir = fs_host_directory(base, ".");
    while (dir != FS_HANDLE_INVALID) {
        struct stat here, above;
        if (fstat(dir, &here) || fsync(dir)) {
            fs_host_close(dir);
            return false;
        }
        fs_handle parent = fs_host_directory(dir, "..");
        fs_host_close(dir);
        if (parent == FS_HANDLE_INVALID)
            return false;
        if (fstat(parent, &above)) {
            fs_host_close(parent);
            return false;
        }
        if (here.st_dev != above.st_dev || here.st_ino == above.st_ino) {
            fs_host_close(parent);
            return true;
        }
        dir = parent;
    }
    return false;
#endif
}

int rl_orbis_save_memory_open(uint32_t user, uint32_t slot, bool create, rl_save_mount **out, char title[10])
{
    pthread_mutex_lock(&g_mount_lock);
    bool configured = download_id[0] != 0;
    bool missing = false;
    fs_handle base = configured ? download_open_mode("save-memory", create ? NULL : &missing) : FS_HANDLE_INVALID;
    int result = !configured ? EINVAL : errno;
    if (base != FS_HANDLE_INVALID && title)
        memcpy(title, download_id, sizeof download_id);
    pthread_mutex_unlock(&g_mount_lock);
    if (base == FS_HANDLE_INVALID)
        return result;
    if (!save_memory_sync_path(base)) {
        fs_host_close(base);
        return EIO;
    }
    char identity[32];
    snprintf(identity, sizeof identity, "./u%08" PRIx32 "-s%08" PRIx32, user, slot);
    result = create ? rl_save_open_at(identity, (intptr_t)base, out) :
                      rl_save_open_existing_at(identity, (intptr_t)base, out);
    fs_host_close(base);
    return result;
}

static bool save_slot_valid(fs_handle user, const char *name)
{
    fs_handle slot = fs_host_directory(user, name);
    if (slot == FS_HANDLE_INVALID)
        return false;
    fs_handle sys = fs_host_directory(slot, "sce_sys");
    fs_host_close(slot);
    if (sys == FS_HANDLE_INVALID)
        return false;
    uint8_t param[1328];
    fs_entry entry;
    int fd = !fs_host_stat(sys, "param.bin", &entry) && entry.regular && entry.size == sizeof param ?
             fs_host_file(sys, "param.bin", O_RDONLY) : -1;
    fs_host_close(sys);
    if (fd < 0)
        return false;
    bool ok = read(fd, param, sizeof param) == (int)sizeof param;
    return !close(fd) && ok && memchr(param, 0, 128) && memchr(param + 128, 0, 128) &&
           memchr(param + 256, 0, 1024) && !rl_ld32(param, 1284) && !memcmp(param + 1296, (uint8_t[32]){0}, 32);
}

int rl_orbis_save_directory_list(char (*names)[32])
{
    bool missing = false;
    pthread_mutex_lock(&g_mount_lock);
    fs_handle root = download_id[0] ? download_open_mode("savedata", &missing) : FS_HANDLE_INVALID;
    pthread_mutex_unlock(&g_mount_lock);
    if (root == FS_HANDLE_INVALID)
        return missing ? 0 : -1;
    fs_handle user = fs_host_directory(root, "1");
    int error = errno;
    fs_host_close(root);
    if (user == FS_HANDLE_INVALID)
        return error == ENOENT ? 0 : -1;
    fs_iter it;
    int count = 0, rc = -1;
    bool damaged = false;
    if (!fs_iter_start(user, &it)) {
        char entry[FS_GUEST_PATH + 1];
        while ((rc = fs_iter_next(user, &it, entry)) > 0) {
            if (!strcmp(entry, ".") || !strcmp(entry, ".."))
                continue;
            size_t len = strlen(entry);
            if (!names || count == RL_ORBIS_SAVE_LIST_MAX || !len || len >= 32 ||
                strspn(entry, "abcdefghijklmnopqrstuvwxyz0123456789-") != len)
                break;
            if (!save_slot_valid(user, entry)) {
                damaged = true;
                break;
            }
            memcpy(names[count++], entry, len + 1);
        }
        fs_iter_end(&it);
    }
    fs_host_close(user);
    return damaged ? -2 : rc == 0 ? count : -1;
}

#include "temporary_mount.inc"

#ifndef _WIN32
static bool download_remaining(fs_handle dir, unsigned depth, unsigned *budget, uint64_t *kb)
{
    fs_iter it;
    if (!depth || fs_iter_start(dir, &it))
        return false;
    char name[FS_GUEST_PATH + 1];
    int rc;
    while ((rc = fs_iter_next(dir, &it, name)) > 0) {
        if (!strcmp(name, ".") || !strcmp(name, ".."))
            continue;
        fs_entry entry;
        if (!*budget || fs_host_stat(dir, name, &entry) || entry.link)
            break;
        --*budget;
        if (entry.regular) {
            uint64_t used = entry.size / 1024 + (entry.size % 1024 != 0);
            *kb = used < *kb ? *kb - used : 0;
        } else if (entry.directory) {
            fs_handle child = fs_host_directory(dir, name);
            if (child == FS_HANDLE_INVALID)
                break;
            bool ok = download_remaining(child, depth - 1, budget, kb);
            fs_host_close(child);
            if (!ok)
                break;
        } else {
            break;
        }
    }
    fs_iter_end(&it);
    return rc == 0;
}
#endif

static bool download_available(uint64_t *kb, bool *overflow)
{
#ifndef _WIN32
    bool missing = false;
    pthread_mutex_lock(&g_mount_lock);
    const uint64_t mib = download_mib;
    *overflow = mib > UINT64_MAX / 1024;
    fs_handle root = FS_HANDLE_INVALID;
    if (!*overflow && mib && download_id[0] && rl_orbis_ps5_space())
        root = download_root == FS_HANDLE_INVALID ? download_open_mode("download0", &missing)
                                                  : fs_host_directory(download_root, ".");
    pthread_mutex_unlock(&g_mount_lock);
    if (root == FS_HANDLE_INVALID)
        return false;
    *kb = mib * 1024;
    struct statvfs st;
    unsigned budget = 65536;
    bool ok = download_remaining(root, 16, &budget, kb) && !fstatvfs(root, &st) && st.f_frsize &&
              st.f_bavail <= UINT64_MAX / st.f_frsize;
    fs_host_close(root);
    if (!ok)
        return false;
    uint64_t available = (uint64_t)st.f_bavail * st.f_frsize / 1024;
    if (*kb > available)
        *kb = available;
    pthread_mutex_lock(&g_mount_lock);
    bool announce = !download_space_announced;
    download_space_announced = true;
    pthread_mutex_unlock(&g_mount_lock);
    if (announce)
        rl_log(RL_LOG_INFO, "orbis-fs", "compatibility assumption: /download0 uses MiB quota, per-file KiB rounding and a host space cap");
    return true;
#else
    (void)kb;
    (void)overflow;
    return false;
#endif
}

uint64_t h_sceAppContentDownloadDataGetAvailableSpaceKb(rl_orbis_call *k)
{
    const char *api = "sceAppContentDownloadDataGetAvailableSpaceKb";
    const uint64_t addr = k->a[0], out = k->a[1];
    if (!rl_orbis_app_content_ready())
        rl_orbis_stop("orbis-app-content", "%s: not initialized", api);
    if (!out)
        return UINT32_C(0x80d90002);
    char point[16];
    if (!addr || !rl_orbis_guest_accessible(addr, sizeof point, RL_VM_R) || !rl_orbis_read(addr, point, sizeof point) ||
        memcmp(point, "/download0", sizeof "/download0"))
        rl_orbis_stop("orbis-app-content", "%s: unsupported mount point", api);
    uint64_t kb;
    if ((addr <= out ? out - addr < sizeof point : addr - out < sizeof kb) ||
        !rl_orbis_guest_accessible(out, sizeof kb, RL_VM_W))
        rl_orbis_stop("orbis-app-content", "%s: invalid output", api);
    bool overflow = false;
    if (!download_available(&kb, &overflow))
        rl_orbis_stop("orbis-app-content", "%s: %s", api, overflow ? "quota overflow" : "download space unavailable");
    if (RL_HOST_BE)
        kb = __builtin_bswap64(kb);
    if (!rl_orbis_write(out, &kb, sizeof kb))
        rl_orbis_stop("orbis-app-content", "%s: invalid output", api);
    return 0;
}


static fs_handle download_directory(const char *path, int *error)
{
    if (is_temp0(path)) {
        fs_handle dir = temp_root == FS_HANDLE_INVALID ? FS_HANDLE_INVALID : fs_host_directory(temp_root, ".");
        *error = temp_root == FS_HANDLE_INVALID ? ENOENT : errno;
        return dir;
    }
    if (!download_enabled || !download_id[0] || !rl_orbis_ps5_space()) {
        *error = ENOENT;
        return FS_HANDLE_INVALID;
    }
    if (download_root == FS_HANDLE_INVALID)
        download_root = download_open_root("download0");
    if (download_root == FS_HANDLE_INVALID) {
        *error = errno;
        return FS_HANDLE_INVALID;
    }
    if (!download_announced) {
        download_announced = true;
        rl_log(RL_LOG_INFO, "orbis-fs", "compatibility assumption: positive downloadDataSize enables persistent /download0; writes are not quota-limited");
    }
#ifdef _WIN32
    HANDLE dir;
    if (!DuplicateHandle(GetCurrentProcess(), download_root, GetCurrentProcess(), &dir, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
        *error = fs_win_error(GetLastError());
        return FS_HANDLE_INVALID;
    }
    *error = 0;
    return dir;
#else
    fs_handle dir = fs_host_directory(download_root, ".");
    *error = errno;
    return dir;
#endif
}

static bool is_download0(const char *path)
{
    return !strncmp(path, "/download0", 10) && (!path[10] || path[10] == '/');
}

static bool is_writable_mount(const char *path)
{
    return is_download0(path) || is_temp0(path);
}

static const char *mutation_mount(const char *path, unsigned index)
{
    if (is_download0(path))
        return index ? "mount root: /download0 (destination)" : "mount root: /download0";
    if (!strncmp(path, "/temp0", 6) && (!path[6] || path[6] == '/'))
        return index ? "mount root: /temp0 (destination)" : "mount root: /temp0";
    return index ? "mount root: unrecognized (destination)" : "mount root: unrecognized";
}

static int download_entry_errno(fs_handle parent, const char *leaf)
{
    fs_entry st;
    if (fs_host_stat(parent, leaf, &st))
        return errno;
    if (st.link || (!st.directory && !st.regular))
        return EACCES;
    return st.directory ? 0 : ENOTDIR;
}

/** @brief Mkdir-only compatibility policy: a positive declaration permits a private host mount.
 * obSCEne FW 12.40 statfs failed on /download0 in its public probe context;
 * native presence, persistence, quota/size units and stat mode/owner are unverified.
 * Ordinary directory errors use FreeBSD 11.4 mkdir(2), not measured Sony results.
 */
static int download_mkdir(rl_orbis_call *k, char *path)
{
    const char *api = k->raw ? "sys_mkdir" : "sceKernelMkdir";
    const bool mode_supported = k->raw || (uint32_t)k->a[1] == 0777;
    int error = 0;
    for (const char *p = path + (is_temp0(path) ? 6 : 10); *p;) {
        const char *s = ++p;
        p += strcspn(s, "/");
        size_t n = (size_t)(p - s);
        if (n > FS_GUEST_PATH)
            return RL_ORBIS_ENAMETOOLONG;
        if ((n == 2 && !memcmp(s, "..", n)) || memchr(s, '\\', n) || memchr(s, ':', n))
            return RL_ORBIS_EACCES;
    }
    pthread_mutex_lock(&g_mount_lock);
    bool enabled = is_temp0(path) ? temp_root != FS_HANDLE_INVALID : download_enabled && download_id[0] && rl_orbis_ps5_space();
    fs_handle dir = enabled && mode_supported ? download_directory(path, &error) : FS_HANDLE_INVALID;
    pthread_mutex_unlock(&g_mount_lock);
    if (!enabled || !mode_supported)
        rl_orbis_stop_import_args_detail(k->a, "orbis-fs", api,
            enabled ? "unsupported directory mode" : "no writable guest mount registered", mutation_mount(path, 0));
    if (dir == FS_HANDLE_INVALID) {
        if (error == ENOSPC)
            return RL_ORBIS_ENOSPC;
        rl_orbis_stop_import_args_detail(k->a, "orbis-fs", api, "could not open confined save mount", mutation_mount(path, 0));
    }
    char *p = path + (is_temp0(path) ? 6 : 10);
    while (true) {
        p += strspn(p, "/");
        if (!*p) {
            error = EEXIST;
            break;
        }
        char *end = p + strcspn(p, "/");
        char *rest = end + strspn(end, "/");
        *end = 0;
        if (!strcmp(p, ".")) {
            p = rest;
            continue;
        }
        error = download_entry_errno(dir, p);
        if (!*rest) {
            if (error == ENOENT)
                error = fs_host_mkdir_mode(dir, p, rl_orbis_creation_mode((unsigned)k->a[1] & 0777)) ? errno : 0;
            else if (!error || error == ENOTDIR)
                error = EEXIST;
            break;
        }
        if (error)
            break;
        fs_handle next = fs_host_directory(dir, p);
        error = errno;
        if (next == FS_HANDLE_INVALID)
            break;
        fs_host_close(dir);
        dir = next;
        p = rest;
    }
    fs_host_close(dir);
    switch (error) {
    case 0: case ENOENT: case EEXIST: case ENOTDIR: case EACCES: case ENOSPC: case ENAMETOOLONG: case EROFS:
        return error ? guest_errno(error) : 0;
    default:
        rl_orbis_stop_import_args_detail(k->a, "orbis-fs", api, "unsupported host mkdir result", "mount root: /download0");
    }
}

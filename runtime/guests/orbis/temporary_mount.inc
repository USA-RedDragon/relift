static bool is_temp0(const char *path)
{
    return !strncmp(path, "/temp0", 6) && (!path[6] || path[6] == '/');
}

static fs_handle temp_generation(bool format)
{
    fs_handle root = download_open_root("temp0");
    if (root == FS_HANDLE_INVALID)
        return root;
    fs_handle current = FS_HANDLE_INVALID;
    for (unsigned i = 0; i < 65536; ++i) {
        char name[16];
        snprintf(name, sizeof name, "g%u", i);
        fs_handle next = fs_host_directory(root, name);
        if (next == FS_HANDLE_INVALID) {
            if (errno != ENOENT)
                break;
            if (current == FS_HANDLE_INVALID || format) {
                if (fs_host_mkdir(root, name))
                    break;
                if (current != FS_HANDLE_INVALID)
                    fs_host_close(current);
                current = fs_host_directory(root, name);
            }
            fs_host_close(root);
            return current;
        }
        if (current != FS_HANDLE_INVALID)
            fs_host_close(current);
        current = next;
    }
    if (current != FS_HANDLE_INVALID)
        fs_host_close(current);
    fs_host_close(root);
    return FS_HANDLE_INVALID;
}

static uint64_t temp_mount(const char *api, uint32_t option, uint64_t out)
{
    if (!rl_orbis_app_content_ready())
        return UINT32_C(0x80d90001);
    if (option > 1)
        rl_orbis_stop("orbis-app-content", "%s: unsupported option=%u", api, option);
    const char point[16] = "/temp0";
    if (!out || !rl_orbis_guest_accessible(out, sizeof point, RL_VM_W))
        return UINT32_C(0x80d90002);
    pthread_mutex_lock(&g_mount_lock);
    if (temp_root != FS_HANDLE_INVALID) {
        pthread_mutex_unlock(&g_mount_lock);
        rl_orbis_stop("orbis-app-content", "%s: repeated temporary mount", api);
    }
    if (download_id[0] && rl_orbis_ps5_space())
        temp_root = temp_generation(option == 1);
    if (temp_root == FS_HANDLE_INVALID || !rl_orbis_write(out, point, sizeof point)) {
        if (temp_root != FS_HANDLE_INVALID)
            fs_host_close(temp_root);
        temp_root = FS_HANDLE_INVALID;
        pthread_mutex_unlock(&g_mount_lock);
        rl_orbis_stop("orbis-app-content", "%s: private temporary directory unavailable", api);
    }
    pthread_mutex_unlock(&g_mount_lock);
    return 0;
}

uint64_t h_sceAppContentTemporaryDataMount2(rl_orbis_call *k)
{
    return temp_mount("sceAppContentTemporaryDataMount2", (uint32_t)k->a[0], k->a[1]);
}

uint64_t h_sceAppContentTemporaryDataMount(rl_orbis_call *k)
{
    return temp_mount("sceAppContentTemporaryDataMount", 1, k->a[0]);
}

enum temp_op { TEMP_UNMOUNT, TEMP_FORMAT, TEMP_SPACE };

static uint64_t temp_operation(rl_orbis_call *k, enum temp_op op, const char *api)
{
    if (!rl_orbis_app_content_ready())
        return UINT32_C(0x80d90001);
    char point[16];
    if (!k->a[0] || !rl_orbis_guest_accessible(k->a[0], sizeof point, RL_VM_R) ||
        !rl_orbis_read(k->a[0], point, sizeof point) ||
        (op == TEMP_SPACE && (!k->a[1] || !rl_orbis_guest_accessible(k->a[1], 8, RL_VM_W))))
        return UINT32_C(0x80d90002);
    pthread_mutex_lock(&g_mount_lock);
    if (temp_root == FS_HANDLE_INVALID || memcmp(point, "/temp0", sizeof "/temp0")) {
        pthread_mutex_unlock(&g_mount_lock);
        return UINT32_C(0x80d90004);
    }
    bool ok = false;
    if (op == TEMP_SPACE) {
#ifndef _WIN32
        struct statvfs st;
        if (!fstatvfs(temp_root, &st) && st.f_frsize && st.f_bavail <= UINT64_MAX / st.f_frsize) {
            uint64_t kb = (uint64_t)st.f_bavail * st.f_frsize / 1024;
            if (RL_HOST_BE)
                kb = __builtin_bswap64(kb);
            ok = rl_orbis_write(k->a[1], &kb, sizeof kb);
        }
#endif
    } else {
        fs_handle next = op == TEMP_FORMAT ? temp_generation(true) : FS_HANDLE_INVALID;
        if (op == TEMP_UNMOUNT || next != FS_HANDLE_INVALID) {
            fs_host_close(temp_root);
            temp_root = next;
            ok = true;
        }
    }
    pthread_mutex_unlock(&g_mount_lock);
    if (!ok)
        rl_orbis_stop("orbis-app-content", "%s: temporary filesystem operation unavailable", api);
    return 0;
}

uint64_t h_sceAppContentTemporaryDataUnmount(rl_orbis_call *k)
{
    return temp_operation(k, TEMP_UNMOUNT, "sceAppContentTemporaryDataUnmount");
}

uint64_t h_sceAppContentTemporaryDataFormat(rl_orbis_call *k)
{
    return temp_operation(k, TEMP_FORMAT, "sceAppContentTemporaryDataFormat");
}

uint64_t h_sceAppContentTemporaryDataGetAvailableSpaceKb(rl_orbis_call *k)
{
    return temp_operation(k, TEMP_SPACE, "sceAppContentTemporaryDataGetAvailableSpaceKb");
}

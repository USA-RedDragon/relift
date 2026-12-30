static atomic_bool memory_warned;
static pthread_mutex_t memory_lock = PTHREAD_MUTEX_INITIALIZER;

enum { MEMORY_EVENT_BYTES = 104, MEMORY_EVENT_CAPACITY = 32 };
static uint8_t memory_events[MEMORY_EVENT_CAPACITY][MEMORY_EVENT_BYTES];
static unsigned memory_event_head, memory_event_count;

static void memory_event_reset(void)
{
    pthread_mutex_lock(&memory_lock);
    memory_event_head = memory_event_count = 0;
    pthread_mutex_unlock(&memory_lock);
}

/** @brief Queue only after checking the committed slot under the same mutex as Set and polling. */
static void memory_event_post(uint32_t user, const char title[10])
{
    uint8_t *event = memory_events[(memory_event_head + memory_event_count) % MEMORY_EVENT_CAPACITY];
    memset(event, 0, MEMORY_EVENT_BYTES);
    rl_st32(event, 0, 3);
    rl_st32(event, 8, user);
    memcpy(event + 16, title, 10);
    memcpy(event + 32, "sce_sdmemory", sizeof "sce_sdmemory");
    ++memory_event_count;
}

#define SAVE_MEMORY_NOT_READY UINT32_C(0x809f0012)
#define SAVE_MEMORY_MAX (32u * 1024u * 1024u)

enum { MEMORY_SETUP_SET_PARAM = 1u, MEMORY_SETUP_DOUBLE_BUFFER = 2u };
enum { MEMORY_PARAM_SIZE = 1328, MEMORY_PARAM_TIME = 1288 };

typedef enum { MEMORY_SETUP, MEMORY_GET, MEMORY_SET, MEMORY_SYNC } save_memory_op;

static bool memory_param_valid(const uint8_t *param)
{
    return memchr(param, 0, 128) && memchr(param + 128, 0, 128) && memchr(param + 256, 0, 1024);
}

static int memory_record_load(rl_save_mount *mount, const char *file, void *bytes, size_t size)
{
    int fd = rl_save_work_file(mount, file, O_RDONLY);
    if (fd < 0)
        return errno;
    FILE *f = fdopen(fd, "rb");
    if (!f) {
        close(fd);
        return EIO;
    }
    bool ok = fread(bytes, 1, size, f) == size && fgetc(f) == EOF && !ferror(f);
    return fclose(f) || !ok ? EIO : 0;
}

static bool memory_record_store(rl_save_mount *mount, const char *file, const void *bytes, size_t size)
{
    int fd = rl_save_work_file(mount, file, O_WRONLY | O_CREAT | O_TRUNC);
    if (fd < 0)
        return false;
    FILE *f = fdopen(fd, "wb");
    if (!f) {
        close(fd);
        return false;
    }
    bool ok = fwrite(bytes, 1, size, f) == size;
    return !fclose(f) && ok;
}

static bool memory_assumed(const char *name)
{
    if (!rl_orbis_local_control(name) && !rl_orbis_local_control("save-memory"))
        return false;
    if (!atomic_exchange(&memory_warned, true))
        rl_log(RL_LOG_WARN, "orbis-assume", "save-memory: using PS5 compatibility-project layouts and results, not console measurements");
    return true;
}

static bool memory_reserved(const uint8_t *bytes, size_t count)
{
    for (size_t i = 0; i < count; ++i)
        if (bytes[i])
            return true;
    return false;
}

/** @brief Transfer only through the journal's pinned working directory. */
static const char *memory_file(rl_save_mount *mount, save_memory_op op, uint64_t want, uint64_t offset,
                               void *bytes, size_t length, uint64_t *existed, bool *commit, bool *missing)
{
    int flags = op == MEMORY_GET || op == MEMORY_SYNC ? O_RDONLY : O_RDWR;
    bool created = false;
    int fd = rl_save_work_file(mount, "memory.bin", flags);
    if (fd < 0 && errno == ENOENT) {
        uint8_t options[4], param[MEMORY_PARAM_SIZE];
        if (memory_record_load(mount, "options.bin", options, sizeof options) != ENOENT ||
            memory_record_load(mount, "param.bin", param, sizeof param) != ENOENT)
            return "host backing data missing";
        if (op != MEMORY_SETUP) {
            *missing = true;
            return NULL;
        }
        fd = rl_save_work_file(mount, "memory.bin", flags | O_CREAT | O_EXCL);
        created = true;
    }
    if (fd < 0)
        return "host backing file open failed";
    FILE *f = fdopen(fd, flags == O_RDONLY ? "rb" : "r+b");
    if (!f) {
        close(fd);
        return "host backing stream open failed";
    }
    const char *error = NULL;
    long size = fseek(f, 0, SEEK_END) == 0 ? ftell(f) : -1;
    if (size < 0 || (!size && !created) || (unsigned long)size > SAVE_MEMORY_MAX)
        error = "host backing size invalid";
    else if (op == MEMORY_SETUP) {
        *existed = (uint64_t)size;
        if (created) {
            if (fseek(f, (long)want - 1, SEEK_SET) || fputc(0, f) == EOF)
                error = "host backing creation failed";
            else
                *commit = true;
        } else if ((uint64_t)size != want) {
            error = "setup resize is not modeled";
        }
    } else if (offset > (uint64_t)size || length > (uint64_t)size - offset) {
        error = "data offset/length exceeds setup size";
    } else if (length && fseek(f, (long)offset, SEEK_SET)) {
        error = "host backing seek failed";
    } else if (op == MEMORY_GET && length && fread(bytes, 1, length, f) != length) {
        error = "host backing read failed";
    } else if (op == MEMORY_SET && length) {
        if (fwrite(bytes, 1, length, f) != length)
            error = "host backing write failed";
        else
            *commit = true;
    }
    if (fclose(f) && !error)
        error = "host backing close failed";
    return error;
}

static const char *memory_metadata(rl_save_mount *mount, save_memory_op op, uint32_t requested, bool has_param,
                                   size_t length, uint8_t *param, bool *commit)
{
    uint8_t wire_flags[4];
    int result = memory_record_load(mount, "options.bin", wire_flags, sizeof wire_flags);
    if (result != 0 && result != ENOENT)
        return "host backing setup flags invalid";
    uint32_t flags = result == ENOENT ? 0 : rl_ld32(wire_flags, 0);
    if (flags & ~(uint32_t)(MEMORY_SETUP_SET_PARAM | MEMORY_SETUP_DOUBLE_BUFFER))
        return "host backing setup flags invalid";
    uint8_t previous[MEMORY_PARAM_SIZE];
    uint8_t *stored = (op == MEMORY_SET || op == MEMORY_SETUP) && has_param ? previous : param;
    int loaded = memory_record_load(mount, "param.bin", stored, MEMORY_PARAM_SIZE);
    if (flags & MEMORY_SETUP_SET_PARAM) {
        if (loaded || !memory_param_valid(stored) || memory_reserved(stored + 1284, 4) || memory_reserved(stored + 1296, 32))
            return "host backing param invalid";
    } else if (loaded != ENOENT) {
        return "host backing param without SET_PARAM";
    }
    if (op == MEMORY_SETUP) {
        if (result == 0)
            return flags == requested ? NULL : "setup flags change is not modeled";
        if (!*commit)
            return requested ? "legacy save options cannot be changed" : NULL;
        rl_st32(wire_flags, 0, requested);
        if (!memory_record_store(mount, "options.bin", wire_flags, sizeof wire_flags))
            return "host backing setup flags write failed";
        if (requested & MEMORY_SETUP_SET_PARAM) {
            if (has_param) {
                rl_st64(param, MEMORY_PARAM_TIME, 0);
            } else {
                memset(param, 0, MEMORY_PARAM_SIZE);
                memcpy(param, "Saved Data", sizeof "Saved Data");
            }
            if (!memory_record_store(mount, "param.bin", param, MEMORY_PARAM_SIZE))
                return "host backing param write failed";
        }
        *commit = true;
        return NULL;
    }
    if (has_param && !(flags & MEMORY_SETUP_SET_PARAM))
        return "request param requires SET_PARAM at setup";
    bool update = op == MEMORY_SET && (flags & MEMORY_SETUP_SET_PARAM) && (has_param || length);
    if (update) {
        time_t timestamp = time(NULL);
        if (timestamp == (time_t)-1)
            return "host param mtime unavailable";
        rl_st64(param, MEMORY_PARAM_TIME, (uint64_t)timestamp);
        if (!memory_record_store(mount, "param.bin", param, MEMORY_PARAM_SIZE))
            return "host backing param write failed";
        *commit = true;
    }
    return NULL;
}

static uint64_t memory_call(rl_orbis_call *k, const char *name, save_memory_op op)
{
    const uint8_t sizes[] = { 64, 64, 64, 40 };
    uint8_t record[64], data[64], param[MEMORY_PARAM_SIZE];
    uint32_t user = 0, slot = 0, flags = 0;
    uint64_t addr = 0, size = 0, offset = 0, param_addr = 0;
    const char *error = NULL;
    if (!save_read(k->a[0], record, sizes[op]))
        error = "unmapped request record";
    else if (op == MEMORY_SETUP) {
        user = rl_ld32(record, 4);
        size = rl_ld64(record, 8);
        slot = rl_ld32(record, 40);
        flags = rl_ld32(record, 0);
        param_addr = rl_ld64(record, 24);
        if (flags & ~(uint32_t)(MEMORY_SETUP_SET_PARAM | MEMORY_SETUP_DOUBLE_BUFFER)) error = "unsupported setup flags";
        else if (rl_ld64(record, 16)) error = "nonzero setup icon size";
        else if (param_addr && !(flags & MEMORY_SETUP_SET_PARAM)) error = "setup param requires SET_PARAM";
        else if (param_addr && (!save_read(param_addr, param, sizeof param) || !memory_param_valid(param) ||
                              memory_reserved(param + 1284, 4) || memory_reserved(param + 1296, 32)))
            error = "invalid setup param";
        else if (rl_ld64(record, 32)) error = "setup icon is not modeled";
        else if (memory_reserved(record + 44, 20)) error = "nonzero setup reserved bits";
        else if (!size || size > SAVE_MEMORY_MAX) error = "unsupported setup size";
        else if (k->a[1] && !rl_orbis_guest_accessible(k->a[1], 8, RL_VM_W)) error = "unmapped setup existed size";
    } else if (op == MEMORY_SYNC) {
        user = rl_ld32(record, 0);
        slot = rl_ld32(record, 4);
        if (rl_ld32(record, 8)) error = "nonzero sync flags";
        else if (memory_reserved(record + 12, 28)) error = "nonzero sync reserved bits";
        else if (slot) error = "nonzero sync slot event is not modeled";
    } else {
        bool set = op == MEMORY_SET;
        size_t tail = set ? 40u : 36u;
        user = rl_ld32(record, 0);
        slot = rl_ld32(record, set ? 36 : 32);
        uint64_t desc = rl_ld64(record, 8);
        param_addr = rl_ld64(record, 16);
        if (rl_ld32(record, 4)) error = "nonzero request padding";
        else if (rl_ld64(record, 24)) error = "request icon is not modeled";
        else if (set && rl_ld32(record, 32) != (desc ? 1u : 0u)) error = "unsupported set data count (scatter)";
        else if (memory_reserved(record + tail, sizeof record - tail)) error = "nonzero request reserved bits";
        else if (!desc && !param_addr) error = "request has no data descriptor or param";
        else if (desc && !save_read(desc, data, sizeof data)) error = "unmapped data descriptor";
        else if (desc && memory_reserved(data + 24, 40)) error = "nonzero data reserved bits";
        else if (desc) {
            addr = rl_ld64(data, 0);
            size = rl_ld64(data, 8);
            offset = rl_ld64(data, 16);
            if (size > SAVE_MEMORY_MAX || offset > UINT64_MAX - size) error = "data offset/length overflow";
            else if (size && (!addr || !rl_orbis_guest_accessible(addr, (size_t)size, set ? RL_VM_R : RL_VM_W)))
                error = "unmapped data buffer";
        }
        if (!error && param_addr) {
            if (set) {
                if (!save_read(param_addr, param, sizeof param)) error = "unmapped set param";
                else if (memory_reserved(param + 1284, 4)) error = "nonzero param padding";
                else if (memory_reserved(param + 1296, 32)) error = "nonzero param reserved bits";
                else if (!memory_param_valid(param)) error = "unterminated param text";
            } else if (!rl_orbis_guest_accessible(param_addr, sizeof param, RL_VM_W)) {
                error = "unmapped get param";
            } else if (size && (addr <= param_addr ? param_addr - addr < size : addr - param_addr < sizeof param)) {
                error = "get data buffer overlaps param output";
            }
        }
    }
    if (error)
        rl_orbis_stop_import_args(k->a, "orbis-save-data", name, error);
    if (user > INT32_MAX)
        rl_orbis_stop_import_args(k->a, "orbis-save-data", name, "unsupported user ID");

    size_t length = (op == MEMORY_GET || op == MEMORY_SET) ? (size_t)size : 0;
    void *bytes = length ? malloc(length) : NULL;
    if (length && !bytes)
        rl_orbis_stop_import_args(k->a, "orbis-save-data", name, "cannot stage data buffer");
    if (op == MEMORY_SET && length && !save_read(addr, bytes, length)) {
        free(bytes);
        rl_orbis_stop_import_args(k->a, "orbis-save-data", name, "unmapped set data buffer");
    }

    rl_save_mount *mount = NULL;
    uint64_t existed = 0;
    bool commit = false, missing = false;
    char title[10];
    pthread_mutex_lock(&memory_lock);
    int result = rl_orbis_save_memory_open(user, slot, op == MEMORY_SETUP, &mount, op == MEMORY_SYNC ? title : NULL);
    if (result == ENOENT && op != MEMORY_SETUP)
        missing = true;
    else if (result)
        error = result == EBUSY ? "host save transaction busy" : "host save root/title unavailable or transaction open failed";
    else {
        error = memory_file(mount, op, size, offset, bytes, length, &existed, &commit, &missing);
        if (!error && !missing)
            error = memory_metadata(mount, op, flags, param_addr != 0, length, param, &commit);
        if (!error && commit && rl_save_commit(mount))
            error = "host save commit failed";
        rl_save_close(mount);
    }
    if (!error && !missing && op == MEMORY_SYNC) {
        if (memory_event_count == MEMORY_EVENT_CAPACITY)
            error = "save memory event queue capacity exhausted";
        else
            memory_event_post(user, title);
    }
    pthread_mutex_unlock(&memory_lock);
    if (!error && !missing) {
        if (op == MEMORY_GET && length && !rl_orbis_write(addr, bytes, length))
            error = "unmapped get data buffer";
        if (!error && op == MEMORY_GET && param_addr && !rl_orbis_write(param_addr, param, sizeof param))
            error = "unmapped get param";
        if (op == MEMORY_SETUP && k->a[1]) {
            uint8_t out[8];
            rl_st64(out, 0, existed);
            if (!rl_orbis_write(k->a[1], out, sizeof out))
                error = "unmapped setup existed size";
        }
    }
    free(bytes);
    if (error)
        rl_orbis_stop_import_args(k->a, "orbis-save-data", name, error);
    return missing ? SAVE_MEMORY_NOT_READY : 0;
}

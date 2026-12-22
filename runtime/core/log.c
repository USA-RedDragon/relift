/**
 * @file log.c
 * @brief Logging, report-once keys, the unknown-call reporter, environment
 * configuration, the clock and the program's own files (executable path,
 * shipped assets).
 */
#include "core.h"
#include "gdbstub.h"
#include "number.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#if defined(_WIN32)
#include <windows.h>
#include <psapi.h>
#else
#include <pthread.h>
#include <unistd.h>
#if defined(__linux__) || defined(__ANDROID__)
#include <sys/auxv.h>
#endif
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#include <mach/mach.h>
#endif
#endif

static rl_config g_cfg = { false, false, RL_LOG_INFO, 0, 0, false };
#if defined(_WIN32)
static SRWLOCK g_log_lock = SRWLOCK_INIT;
static void log_lock(void) { AcquireSRWLockExclusive(&g_log_lock); }
static void log_unlock(void) { ReleaseSRWLockExclusive(&g_log_lock); }
#else
static pthread_mutex_t g_log_lock = PTHREAD_MUTEX_INITIALIZER;
static void log_lock(void) { pthread_mutex_lock(&g_log_lock); }
static void log_unlock(void) { pthread_mutex_unlock(&g_log_lock); }
#endif

void rl_log_fork(int step)
{
    switch (step) {
    case RL_FORK_PREPARE:
        log_lock();
        break;
    case RL_FORK_PARENT:
        log_unlock();
        break;
    default:
#if defined(_WIN32)
        InitializeSRWLock(&g_log_lock);
#else
        pthread_mutex_init(&g_log_lock, NULL);
#endif
        break;
    }
}

/** @brief Size of the report-once key set (open addressing). */
#define ONCE_SLOTS 4096u
static uint64_t g_once[ONCE_SLOTS];
static bool g_once_used[ONCE_SLOTS];

static bool g_level_read;
#if defined(RL_DEBUG_STUB)
/** @brief The last log lines, for the diagnostic snapshot (rl_log_tail); guarded by the log lock. */
#define RING_LINES 512u
#define RING_COLS 320
static char g_ring[RING_LINES][RING_COLS];
static size_t g_ring_next;
static void (*g_tee)(void *user, const char *tag, const char *msg);
static void *g_tee_user;
#endif

rl_config *rl_cfg(void) { return &g_cfg; }

static bool env_flag(const char *name)
{
    const char *v = getenv(name);
    return v && *v && strcmp(v, "0") != 0 && strcmp(v, "false") != 0;
}

/** @brief Sets the log level from `RELIFT_LOG`. */
static void read_log_level(void)
{
    const char *v = getenv("RELIFT_LOG");
    g_cfg.log_level = RL_LOG_INFO;
    if (v) {
        if (!strcmp(v, "debug"))
            g_cfg.log_level = RL_LOG_DEBUG;
        else if (!strcmp(v, "warn"))
            g_cfg.log_level = RL_LOG_WARN;
        else if (!strcmp(v, "error"))
            g_cfg.log_level = RL_LOG_ERROR;
    }
    __atomic_store_n(&g_level_read, true, __ATOMIC_RELEASE);
}

static uint32_t env_u32(const char *name)
{
    const char *v = getenv(name);
    if (!v)
        return 0;
    uint64_t parsed;
    char error[160];
    if (!rl_number_u64(name, v, 0, 0, UINT32_MAX, &parsed, error, sizeof error)) {
        fprintf(stderr, "relift: %s\n", error);
        exit(2);
    }
    return (uint32_t)parsed;
}

void rl_config_load(void)
{
    g_cfg.strict = env_flag("RELIFT_STRICT");
    g_cfg.trace_os = env_flag("RELIFT_TRACE_OS");
    read_log_level();
    g_cfg.host_page = env_u32("RELIFT_HOST_PAGE");
    if (g_cfg.host_page && (g_cfg.host_page < rl_os_page_size() ||
                            (g_cfg.host_page & (g_cfg.host_page - 1)))) {
        fprintf(stderr, "relift: invalid RELIFT_HOST_PAGE (expected 0 or a power of two from %u to 2147483648)\n",
                rl_os_page_size());
        exit(2);
    }
    const char *address_bits = getenv("RELIFT_ADDRESS_BITS");
    uint64_t parsed;
    char error[160];
    if (address_bits && (!rl_number_u64("RELIFT_ADDRESS_BITS", address_bits, 0, 0, UINT32_MAX,
                                       &parsed, error, sizeof error) || (parsed != 36 && parsed != 39))) {
        fprintf(stderr, "relift: invalid RELIFT_ADDRESS_BITS (expected 36 or 39)\n");
        exit(2);
    }
    g_cfg.address_bits = address_bits ? (uint32_t)parsed : 0;
    g_cfg.loaded = true;
}

void rl_vlog(int level, const char *tag, const char *fmt, va_list ap)
{
    static const char *const names[] = { "debug", "info", "warn", "error" };
    if (!__atomic_load_n(&g_level_read, __ATOMIC_ACQUIRE)) {
        log_lock();
        if (!g_level_read)
            read_log_level();
        log_unlock();
    }
    if (level < g_cfg.log_level)
        return;
    log_lock();
#if defined(RL_DEBUG_STUB)
    /* The diagnostic snapshot (snapshot.h) keeps the last lines: formatted once, written to both places. */
    va_list again;
    va_copy(again, ap);
    char *slot = g_ring[g_ring_next++ % RING_LINES];
    int head = snprintf(slot, RING_COLS, "[relift %s %s] ", names[level & 3], tag);
    if (head > 0 && head < RING_COLS)
        vsnprintf(slot + head, (size_t)(RING_COLS - head), fmt, again);
    va_end(again);
    if (g_tee && head > 0 && head < RING_COLS)
        g_tee(g_tee_user, tag, slot + head);
#endif
    fprintf(stderr, "[relift %s %s] ", names[level & 3], tag);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    fflush(stderr);
    log_unlock();
}

#if defined(RL_DEBUG_STUB)
void rl_log_tee(void (*fn)(void *user, const char *tag, const char *msg), void *user)
{
    log_lock();
    g_tee = fn;
    g_tee_user = user;
    log_unlock();
}

size_t rl_log_tail(char *out, size_t size, size_t lines)
{
    log_lock();
    size_t have = g_ring_next < RING_LINES ? g_ring_next : RING_LINES;
    if (lines > have)
        lines = have;
    size_t o = 0;
    for (size_t i = g_ring_next - lines; i < g_ring_next; i++) {
        const char *l = g_ring[i % RING_LINES];
        size_t n = strlen(l);
        if (o + n + 2 > size)
            break;
        memcpy(out + o, l, n);
        out[o + n] = '\n';
        o += n + 1;
    }
    log_unlock();
    if (o < size)
        out[o] = 0;
    return o;
}
#endif

void rl_log(int level, const char *tag, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    rl_vlog(level, tag, fmt, ap);
    va_end(ap);
}

bool rl_once(uint64_t key)
{
    uint64_t h = key * 0x9E3779B97F4A7C15ull;
    bool fresh = false;
    log_lock();
    for (uint32_t i = 0; i < ONCE_SLOTS; i++) {
        uint32_t s = (uint32_t)((h >> 40) + i) & (ONCE_SLOTS - 1);
        if (!g_once_used[s]) {
            g_once_used[s] = true;
            g_once[s] = key;
            fresh = true;
            break;
        }
        if (g_once[s] == key)
            break;
    }
    log_unlock();
    return fresh;
}

void rl_once_reset(void)
{
    log_lock();
    memset(g_once_used, 0, sizeof g_once_used);
    log_unlock();
}

bool rl_report_unknown(uint64_t key, const char *tag, const char *fmt, ...)
{
    if (rl_once(key)) {
        va_list ap;
        va_start(ap, fmt);
        rl_vlog(RL_LOG_WARN, tag, fmt, ap);
        va_end(ap);
    }
    return g_cfg.strict;
}

uint64_t rl_clock_ns(void)
{
#if defined(_WIN32)
    static LONGLONG freq;
    LARGE_INTEGER c;
    if (!freq) {
        LARGE_INTEGER q;
        QueryPerformanceFrequency(&q);
        freq = q.QuadPart;
    }
    QueryPerformanceCounter(&c);
    return rl_muldiv64((uint64_t)c.QuadPart, 1000000000u, (uint64_t)freq);
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
#endif
}

static rl_guest_clock_fn *g_guest_clock;

void rl_set_guest_clock(rl_guest_clock_fn *fn) { __atomic_store_n(&g_guest_clock, fn, __ATOMIC_RELEASE); }

uint64_t rl_guest_clock_ns(void)
{
    rl_guest_clock_fn *fn = __atomic_load_n(&g_guest_clock, __ATOMIC_ACQUIRE);
    return fn ? fn() : rl_clock_ns();
}

uint64_t rl_ns_to_ticks(uint64_t ns)
{
    const rl_guest_desc *guest = rl_core_guest();
    uint32_t denominator = guest->tick_hz_denominator ? guest->tick_hz_denominator : 1u;
    return rl_muldiv64(ns, guest->tick_hz, 1000000000ull * denominator);
}

uint64_t rl_ticks_to_ns(uint64_t ticks)
{
    const rl_guest_desc *guest = rl_core_guest();
    uint32_t denominator = guest->tick_hz_denominator ? guest->tick_hz_denominator : 1u;
    return rl_muldiv64(ticks, 1000000000ull * denominator, guest->tick_hz);
}

uint64_t rl_os_memory_bytes(void)
{
#if defined(_WIN32)
    PROCESS_MEMORY_COUNTERS_EX pmc;
    return K32GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&pmc, sizeof pmc) ? pmc.PrivateUsage : 0;
#elif defined(__APPLE__)
    task_vm_info_data_t info;
    mach_msg_type_number_t n = TASK_VM_INFO_COUNT;
    return task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&info, &n) == KERN_SUCCESS ? info.phys_footprint : 0;
#else
    unsigned long long pages = 0, resident = 0;
    FILE *f = fopen("/proc/self/statm", "r");
    if (!f)
        return 0;
    int got = fscanf(f, "%llu %llu", &pages, &resident);
    fclose(f);
    return got == 2 ? resident * rl_os_page_size() : 0;
#endif
}

uint32_t rl_os_page_size(void)
{
#if defined(_WIN32)
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    return si.dwPageSize ? si.dwPageSize : 4096u;
#else
    long p = sysconf(_SC_PAGESIZE);
    return p > 0 ? (uint32_t)p : 4096u;
#endif
}

uint32_t rl_os_cpu_count(void)
{
#if defined(_WIN32)
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    return si.dwNumberOfProcessors ? si.dwNumberOfProcessors : 1u;
#else
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? (uint32_t)n : 1u;
#endif
}

bool rl_exe_path(char *buf, size_t n)
{
    char path[4096];
#if defined(_WIN32)
    DWORD len = GetModuleFileNameA(NULL, path, sizeof path);
    if (!len || len >= sizeof path)
        return false;
    for (DWORD i = 0; i < len; i++)
        if (path[i] == '\\')
            path[i] = '/';
#elif defined(__APPLE__)
    char raw[4096];
    uint32_t size = sizeof raw;
    if (_NSGetExecutablePath(raw, &size) != 0 || !realpath(raw, path))
        return false;
#elif defined(__wasi__)
    /* a WebAssembly module has no executable file or folder */
    (void)path;
    return false;
#else
    ssize_t len = readlink("/proc/self/exe", path, sizeof path - 1);
    if (len <= 0)
        return false;
    path[len] = 0;
#endif
    size_t m = strlen(path);
    if (m >= n)
        return false;
    memcpy(buf, path, m + 1);
    return true;
}

bool rl_exe_self(char *buf, size_t n)
{
#if defined(__linux__) || defined(__ANDROID__)
    static const char self[] = "/proc/self/exe";
    if (access(self, X_OK) == 0 && n > sizeof self) {
        memcpy(buf, self, sizeof self);
        return true;
    }
#endif
    return rl_exe_path(buf, n);
}

bool rl_exe_dir(char *buf, size_t n)
{
    if (!rl_exe_path(buf, n))
        return false;
    char *slash = strrchr(buf, '/');
    if (!slash)
        return false;
    if (slash == buf)
        slash++;
    *slash = 0;
    return true;
}

static char g_launch_dir[4096];

#if defined(__linux__) || defined(__ANDROID__) || defined(__APPLE__)
__attribute__((constructor)) static void capture_launch_dir(void)
{
#if defined(__APPLE__)
    char raw[4096];
    uint32_t size = sizeof raw;
    if (_NSGetExecutablePath(raw, &size) != 0)
        return;
    const char *name = raw;
#else
    const char *name = (const char *)getauxval(AT_EXECFN);
#endif
    if (!name || !*name)
        return;
    int len;
    if (*name == '/') {
        len = snprintf(g_launch_dir, sizeof g_launch_dir, "%s", name);
    } else {
        char cwd[sizeof g_launch_dir];
        if (!getcwd(cwd, sizeof cwd))
            return;
        while (name[0] == '.' && name[1] == '/')
            name += 2;
        len = snprintf(g_launch_dir, sizeof g_launch_dir, "%s/%s", cwd, name);
    }
    if (len <= 0 || (size_t)len >= sizeof g_launch_dir) {
        g_launch_dir[0] = 0;
        return;
    }
    char *slash = strrchr(g_launch_dir, '/');
    if (slash)
        slash[slash == g_launch_dir] = 0;
    else
        g_launch_dir[0] = 0;
}
#endif

static rl_asset_loader g_asset_loader;

void rl_set_asset_loader(rl_asset_loader fn) { g_asset_loader = fn; }

static void *read_whole_file(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    uint8_t *data = NULL;
    long n = fseek(f, 0, SEEK_END) == 0 ? ftell(f) : -1;
    if (n >= 0 && fseek(f, 0, SEEK_SET) == 0) {
        data = malloc(n ? (size_t)n : 1);
        if (data && fread(data, 1, (size_t)n, f) != (size_t)n) {
            free(data);
            data = NULL;
        }
    }
    fclose(f);
    if (data)
        *len = (size_t)n;
    return data;
}

static void *asset_paths(const char *name, size_t *len, char *list, size_t size)
{
    static const char *const roots[] = { "%s/%s", "%s/../share/relift/%s", "%s/../Resources/%s" };
    char exe[4096], path[4096];
    const char *dirs[] = { g_launch_dir, rl_exe_dir(exe, sizeof exe) ? exe : "" };
    size_t used = 0;
    if (size)
        list[0] = 0;
    for (size_t d = 0; d < sizeof dirs / sizeof *dirs; d++) {
        if (!dirs[d][0] || (d && !strcmp(dirs[0], dirs[d])))
            continue;
        for (size_t i = 0; i < sizeof roots / sizeof *roots; i++) {
            int n = snprintf(path, sizeof path, roots[i], dirs[d], name);
            if (n < 0 || (size_t)n >= sizeof path)
                continue;
            if (len) {
                void *data = read_whole_file(path, len);
                if (data)
                    return data;
            }
            if (used + 1 < size) {
                int written = snprintf(list + used, size - used, "%s%s", used ? ", " : "", path);
                if (written > 0)
                    used += (size_t)written >= size - used ? size - used - 1 : (size_t)written;
            }
        }
    }
    return NULL;
}

void *rl_asset_load(const char *name, size_t *len)
{
    void *data = asset_paths(name, len, NULL, 0);
    return data ? data : g_asset_loader ? g_asset_loader(name, len) : NULL;
}

void rl_asset_paths(const char *name, char *list, size_t size)
{
    (void)asset_paths(name, NULL, list, size);
}

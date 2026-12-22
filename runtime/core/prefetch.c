/** @file prefetch.c
 * @brief Best-effort background read-ahead of the running program's host code.
 */
#include "prefetch.h"

#if defined(__linux__) || defined(__APPLE__) || defined(_WIN32)

#define READ_CHUNK (1u << 20)

static bool fits(uint64_t bytes, uint64_t available) { return bytes && bytes <= available / 4; }
static bool stopped(const bool *stop) { return __atomic_load_n(stop, __ATOMIC_RELAXED); }

#if defined(__linux__)
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <link.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

typedef struct text_span {
    uintptr_t code, start;
    uint64_t bytes, footprint;
} text_span;

static int find_text(struct dl_phdr_info *info, size_t info_size, void *opaque)
{
    (void)info_size;
    text_span *span = opaque;
    for (int i = 0; i < info->dlpi_phnum; ++i) {
        const ElfW(Phdr) *p = &info->dlpi_phdr[i];
        uintptr_t start = info->dlpi_addr + p->p_vaddr;
        if (p->p_type == PT_LOAD && (p->p_flags & PF_X) && span->code >= start && span->code - start < p->p_filesz) {
            span->start = start;
            span->bytes = p->p_filesz;
            span->footprint = p->p_memsz;
            return 1;
        }
    }
    return 0;
}

/** Use the actual file and offset of the mapping, including DSOs mapped directly out of an APK. */
static int open_text(const text_span *span, off_t *offset)
{
    FILE *maps = fopen("/proc/self/maps", "r");
    if (!maps)
        return -1;
    int fd = -1;
    size_t cap = 0;
    char *line = NULL;
    while (getline(&line, &cap, maps) >= 0) {
        uintptr_t lo, hi;
        uint64_t off, inode;
        unsigned maj, min;
        char perm[5];
        int path = 0;
        if (sscanf(line, "%" SCNxPTR "-%" SCNxPTR " %4s %" SCNx64 " %x:%x %" SCNu64 " %n",
                   &lo, &hi, perm, &off, &maj, &min, &inode, &path) != 7 || !path || perm[2] != 'x' || !inode ||
            span->start < lo || span->start >= hi || span->bytes > hi - span->start)
            continue;
        char *name = line + path;
        name[strcspn(name, "\n")] = '\0';
        if (*name != '/' || off > UINT64_MAX - (span->start - lo))
            break;
        fd = open(name, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
        if (fd < 0)
            break;
        struct stat st;
        uint64_t at = off + (span->start - lo);
        if (fstat(fd, &st) || !S_ISREG(st.st_mode) || (uint64_t)st.st_ino != inode ||
            major(st.st_dev) != maj || minor(st.st_dev) != min || st.st_size < 0 ||
            at > (uint64_t)st.st_size || span->bytes > (uint64_t)st.st_size - at) {
            close(fd);
            fd = -1;
        } else {
            *offset = (off_t)at;
        }
        break;
    }
    free(line);
    fclose(maps);
    return fd;
}

typedef struct image_read {
    int fd;
    char *buf;
} image_read;

static void close_image(void *opaque)
{
    image_read *r = opaque;
    free(r->buf);
    close(r->fd);
}

static uint64_t prefetch_image(uintptr_t code, uint64_t available, const bool *stop, bool background)
{
    text_span span = { .code = code };
    if (!available || stopped(stop) || !dl_iterate_phdr(find_text, &span) || !fits(span.footprint, available))
        return 0;
    off_t offset;
    int fd = open_text(&span, &offset);
    if (fd < 0)
        return 0;
    uint64_t done = 0;
#if defined(__ANDROID__)
    if (background) {
        /* Bionic has no pthread_cancel: submit advisory reads rather than waiting for file data. */
        while (done < span.bytes && !stopped(stop)) {
            uint64_t n = span.bytes - done < READ_CHUNK ? span.bytes - done : READ_CHUNK;
            if (posix_fadvise(fd, offset + (off_t)done, (off_t)n, POSIX_FADV_WILLNEED) != 0)
                break;
            done += n;
        }
        close(fd);
        return done;
    }
#endif
    image_read r = { .fd = fd, .buf = malloc(READ_CHUNK) };
#if !defined(__ANDROID__)
    /* The worker disables cancellation while discovering the image and its memory budget. */
    pthread_cleanup_push(close_image, &r);
    if (background)
        pthread_setcancelstate(PTHREAD_CANCEL_ENABLE, NULL);
#endif
    while (r.buf && done < span.bytes && !stopped(stop)) {
        size_t n = span.bytes - done < READ_CHUNK ? (size_t)(span.bytes - done) : READ_CHUNK;
        ssize_t got = pread(fd, r.buf, n, offset + (off_t)done);
        if (got < 0 && errno == EINTR)
            continue;
        if (got <= 0)
            break;
        done += (uint64_t)got;
    }
#if !defined(__ANDROID__)
    if (background)
        pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, NULL);
    pthread_cleanup_pop(1);
#else
    close_image(&r);
#endif
    return done;
}

uint64_t rl_prefetch_image(uintptr_t code, uint64_t available, const bool *stop)
{
    return prefetch_image(code, available, stop, false);
}

static FILE *cgroup_file(const char *dir, const char *name)
{
    char path[PATH_MAX];
    int n = snprintf(path, sizeof path, "%s/%s", dir, name);
    if (n < 0 || (size_t)n >= sizeof path) {
        errno = ENAMETOOLONG;
        return NULL;
    }
    return fopen(path, "r");
}

typedef enum {
    CGROUP_VALUE_UNKNOWN,
    CGROUP_VALUE_MISSING,
    CGROUP_VALUE_UNLIMITED,
    CGROUP_VALUE_FINITE,
} cgroup_value_kind;

static cgroup_value_kind cgroup_value(const char *dir, const char *name, uint64_t *value)
{
    FILE *f = cgroup_file(dir, name);
    if (!f)
        return errno == ENOENT ? CGROUP_VALUE_MISSING : CGROUP_VALUE_UNKNOWN;
    char line[32];
    bool read_line = fgets(line, sizeof line, f) && fgetc(f) == EOF && !ferror(f);
    fclose(f);
    if (!read_line)
        return CGROUP_VALUE_UNKNOWN;
    if (!strcmp(line, "max\n"))
        return CGROUP_VALUE_UNLIMITED;
    size_t digits = strspn(line, "0123456789");
    if (!digits || strcmp(line + digits, "\n"))
        return CGROUP_VALUE_UNKNOWN;
    errno = 0;
    uintmax_t n = strtoumax(line, NULL, 10);
    if (errno || n > UINT64_MAX)
        return CGROUP_VALUE_UNKNOWN;
    *value = (uint64_t)n;
    return CGROUP_VALUE_FINITE;
}

static bool global_cgroup_root(const char *dir)
{
    /* The actual kernel root has neither memory.max nor cgroup.type.
     * A delegated non-root cgroup can be mounted as "/" in a namespace, but still has cgroup.type. */
    FILE *f = cgroup_file(dir, "cgroup.type");
    if (!f)
        return errno == ENOENT;
    fclose(f);
    return false;
}

/* mountinfo escapes whitespace and backslashes in its space-separated fields. */
static void unescape_mount(char *field)
{
    char *out = field;
    for (const char *p = field; *p;) {
        if (*p == '\\' && p[1] >= '0' && p[1] <= '7' && p[2] >= '0' && p[2] <= '7' &&
            p[3] >= '0' && p[3] <= '7') {
            *out++ = (char)((p[1] - '0') * 64 + (p[2] - '0') * 8 + p[3] - '0');
            p += 4;
        } else {
            *out++ = *p++;
        }
    }
    *out = '\0';
}

static uint64_t limit_to_cgroup(uint64_t available)
{
    FILE *f = fopen("/proc/self/cgroup", "r");
    if (!f)
        return 0;
    char *line = NULL, *group = NULL;
    size_t cap = 0;
    while (getline(&line, &cap, f) >= 0)
        if (!strncmp(line, "0::/", 4)) {
            line[strcspn(line, "\n")] = '\0';
            group = strdup(line + 3);
            if (!group)
                available = 0;
            break;
        }
    if (ferror(f))
        available = 0;
    fclose(f);
    if (!group) {
        free(line);
        return available;
    }

    f = fopen("/proc/self/mountinfo", "r");
    bool mapped = false;
    while (available && f && getline(&line, &cap, f) >= 0) {
        const char *fs = strstr(line, " - ");
        if (!fs || strncmp(fs + 3, "cgroup2 ", 8))
            continue;
        char *save;
        if (!strtok_r(line, " ", &save) || !strtok_r(NULL, " ", &save) || !strtok_r(NULL, " ", &save))
            continue;
        char *root = strtok_r(NULL, " ", &save), *mount = strtok_r(NULL, " ", &save);
        if (!root || !mount)
            continue;
        unescape_mount(root);
        unescape_mount(mount);
        size_t root_len = strlen(root), mount_len = strlen(mount);
        if (!strcmp(root, "/"))
            root_len = 0;
        if (strncmp(root, group, root_len) || (group[root_len] && group[root_len] != '/'))
            continue;
        const char *suffix = group + root_len;
        const char *last = strrchr(suffix, '/');
        if (strstr(suffix, "/../") || (last && !strcmp(last, "/..")))
            continue;
        if (!strcmp(suffix, "/"))
            suffix++;
        char dir[PATH_MAX];
        int n = snprintf(dir, sizeof dir, "%s%s", mount, suffix);
        if (n < 0 || (size_t)n >= sizeof dir)
            continue;
        FILE *controllers = cgroup_file(dir, "cgroup.controllers");
        if (!controllers)
            continue;
        fclose(controllers);
        mapped = true;
        /* An ancestor can have less headroom than the leaf (which may even be unlimited). */
        while (available) {
            uint64_t max, current;
            cgroup_value_kind kind = cgroup_value(dir, "memory.max", &max);
            if (kind == CGROUP_VALUE_FINITE) {
                uint64_t remaining = cgroup_value(dir, "memory.current", &current) == CGROUP_VALUE_FINITE &&
                                             current < max ? max - current : 0;
                if (remaining < available)
                    available = remaining;
            } else if (kind != CGROUP_VALUE_UNLIMITED &&
                       !(kind == CGROUP_VALUE_MISSING && !root_len && strlen(dir) == mount_len &&
                         global_cgroup_root(dir))) {
                /* Unknown is not unlimited: a finite limit may be inaccessible. */
                available = 0;
            }
            char *slash = strrchr(dir, '/');
            if (!slash || (size_t)(slash - dir) < mount_len)
                break;
            *slash = '\0';
        }
    }
    if (f)
        fclose(f);
    free(line);
    free(group);
    /* A namespace can hide its cgroup behind an inherited mount with root "/..". */
    return mapped ? available : 0;
}

uint64_t rl_linux_memory_available(void)
{
    FILE *f = fopen("/proc/meminfo", "r");
    char line[128];
    uint64_t kib = 0;
    while (f && fgets(line, sizeof line, f))
        if (sscanf(line, "MemAvailable: %" SCNu64 " kB", &kib) == 1)
            break;
    if (f)
        fclose(f);
    return kib && kib <= UINT64_MAX / 1024 ? limit_to_cgroup(kib * 1024) : 0;
}

static void read_image(rl_prefetch *job)
{
#if !defined(__ANDROID__)
    pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, NULL);
#endif
    if (setpriority(PRIO_PROCESS, 0, 19) == 0)
        (void)prefetch_image(job->code, rl_linux_memory_available(), &job->stop, true);
}

#elif defined(__APPLE__)
#include <dlfcn.h>
#include <mach-o/getsect.h>
#include <mach/mach.h>
#include <sys/mman.h>
#include <unistd.h>

static void read_image(rl_prefetch *job)
{
    Dl_info info;
    unsigned long bytes = 0;
    if (!dladdr((const void *)job->code, &info))
        return;
    uint8_t *text = getsegmentdata((const struct mach_header_64 *)info.dli_fbase, "__TEXT", &bytes);
    if (!text || job->code < (uintptr_t)text || job->code - (uintptr_t)text >= bytes)
        return;
    vm_statistics64_data_t vs;
    mach_msg_type_number_t count = HOST_VM_INFO64_COUNT;
    mach_port_t host = mach_host_self();
    kern_return_t rc = host_statistics64(host, HOST_VM_INFO64, (host_info64_t)&vs, &count);
    mach_port_deallocate(mach_task_self(), host);
    if (rc != KERN_SUCCESS || !fits(bytes, (uint64_t)vs.free_count * (uint64_t)getpagesize()) ||
        pthread_set_qos_class_self_np(QOS_CLASS_BACKGROUND, 0) != 0)
        return;
    for (size_t at = 0; at < bytes && !stopped(&job->stop); at += READ_CHUNK) {
        size_t n = bytes - at < READ_CHUNK ? bytes - at : READ_CHUNK;
        if (madvise(text + at, n, MADV_WILLNEED) != 0)
            break;
    }
}

#elif defined(_WIN32)
#include <windows.h>

static void read_image(rl_prefetch *job)
{
    HMODULE image;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            (LPCWSTR)job->code, &image))
        return;
    const uint8_t *base = (const uint8_t *)image;
    const IMAGE_DOS_HEADER *dos = (const IMAGE_DOS_HEADER *)base;
    const IMAGE_NT_HEADERS *nt = (const IMAGE_NT_HEADERS *)(base + dos->e_lfanew);
    const IMAGE_SECTION_HEADER *sections = IMAGE_FIRST_SECTION(nt);
    MEMORYSTATUSEX mem = { .dwLength = sizeof mem };
    if (!GlobalMemoryStatusEx(&mem) || !SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_IDLE))
        return;
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
        const IMAGE_SECTION_HEADER *s = &sections[i];
        uintptr_t lo = (uintptr_t)base + s->VirtualAddress;
        SIZE_T bytes = s->Misc.VirtualSize;
        if (!(s->Characteristics & IMAGE_SCN_MEM_EXECUTE) || job->code < lo || job->code - lo >= bytes ||
            !fits(bytes, mem.ullAvailPhys))
            continue;
        for (SIZE_T at = 0; at < bytes && !stopped(&job->stop); at += READ_CHUNK) {
            WIN32_MEMORY_RANGE_ENTRY range = { (PVOID)(lo + at), bytes - at < READ_CHUNK ? bytes - at : READ_CHUNK };
            if (!PrefetchVirtualMemory(GetCurrentProcess(), 1, &range, 0))
                break;
        }
        return;
    }
}
#endif

static void *prefetch_worker(void *opaque)
{
    read_image(opaque);
    return NULL;
}

void rl_prefetch_start(rl_prefetch *job, uintptr_t code)
{
    job->code = code;
    job->running = pthread_create(&job->worker, NULL, prefetch_worker, job) == 0;
}

void rl_prefetch_stop(rl_prefetch *job)
{
    if (job->running) {
        __atomic_store_n(&job->stop, true, __ATOMIC_RELAXED);
#if defined(__linux__) && !defined(__ANDROID__)
        /* Interrupt a cancellable pread, not just the gap before the next chunk. */
        pthread_cancel(job->worker);
#endif
        pthread_join(job->worker, NULL);
        job->running = false;
    }
}

#else
void rl_prefetch_start(rl_prefetch *job, uintptr_t code) { (void)job; (void)code; }
void rl_prefetch_stop(rl_prefetch *job) { (void)job; }
#endif

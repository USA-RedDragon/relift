#include <stddef.h>
#include <stdint.h>
#include <stdatomic.h>

extern int open(const char *, int, int);
extern long write(int, const void *, size_t);
extern int close(int);
extern _Noreturn void _exit(int);
extern int sceKernelUsleep(unsigned);
extern int pthread_create(uintptr_t *, const void *, void *(*)(void *), void *);
extern int pthread_join(uintptr_t, void **);

static char log_data[8192];
static unsigned used;
static atomic_uint published;
static atomic_int verdict;
static int collect(void);

static void text(const char *s)
{
    while (*s && used < sizeof log_data) log_data[used++] = *s++;
    atomic_store(&published, used);
}

static void hex(const void *ptr, unsigned size)
{
    const uint8_t *p = ptr;
    while (size-- && used + 2 <= sizeof log_data) {
        log_data[used++] = "0123456789abcdef"[*p >> 4];
        log_data[used++] = "0123456789abcdef"[*p++ & 15];
    }
    text("\n");
}

static int result(int rc)
{
    text("rc-le ");
    hex(&rc, 4);
    return rc;
}

static void fill(void *ptr, size_t n, uint8_t value)
{
    uint8_t *p = ptr;
    while (n--) *p++ = value;
}

static int guarded(const void *ptr, size_t width)
{
    const uint8_t *p = ptr;
    for (unsigned i = 0; i < 16; ++i)
        if (p[i] != 0x67 || p[16 + width + i] != 0x67) {
            text("guard-failed\n");
            return 0;
        }
    return 1;
}

static void *worker(void *unused)
{
    (void)unused;
    int failed = collect();
    text(failed ? "failed\n" : "recorded\n");
    atomic_store(&verdict, failed ? failed : used == sizeof log_data);
    return NULL;
}

static int emit(int fd, const char *p, unsigned count)
{
    while (count) {
        long n = write(fd, p, count);
        if (n <= 0 || (unsigned long)n > count) return 1;
        count -= (unsigned)n;
        p += n;
    }
    return 0;
}

__attribute__((visibility("default"))) int relift_test_main(const char *outdir)
{
    static const char prefix[] = "/data/";
    static const char name[] = "/" PROBE ".txt";
    char path[256];
    if (!outdir) return 1;
    size_t n = 0;
    for (; n < sizeof prefix - 1; ++n) {
        if (outdir[n] != prefix[n]) return 1;
        path[n] = prefix[n];
    }
    if (!outdir[n]) return 1;
    for (; outdir[n]; ++n) {
        char c = outdir[n];
        if (n >= sizeof path - sizeof name || !((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_')) return 1;
        path[n] = c;
    }
    for (size_t i = 0; i < sizeof name; ++i) path[n + i] = name[i];
    int fd = open(path, 0xb01, 0600);
    if (fd < 0) return 1;
    used = 0;
    atomic_store(&verdict, -1);
    text("relift ps4 " PROBE " 1\n");
    uintptr_t thread;
    if (pthread_create(&thread, NULL, worker, NULL)) {
        close(fd);
        return 1;
    }
    unsigned sent = 0;
    for (unsigned tick = 0; tick < 2500; ++tick) {
        int rc = atomic_load(&verdict);
        unsigned end = atomic_load(&published);
        if (emit(fd, log_data + sent, end - sent)) _exit(125);
        sent = end;
        if (rc >= 0) {
            if (pthread_join(thread, NULL)) _exit(125);
            if (rc == 2) { close(fd); _exit(125); }
            return close(fd) ? 1 : rc;
        }
        if (sceKernelUsleep(1000)) break;
    }
    emit(fd, "timeout\n", 8);
    close(fd);
    _exit(124);
}

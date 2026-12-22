#include "gdbtrap.h"

#include "crash.h"
#include <assert.h>
#include <dirent.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

static int changes, fail_at;
static void *live, *staging;

void *__real_mmap(void *addr, size_t len, int prot, int flags, int fd, off_t offset);
void *__wrap_mmap(void *addr, size_t len, int prot, int flags, int fd, off_t offset)
{
    if (!live) {
        assert(prot == (PROT_READ | PROT_EXEC));
        return __real_mmap(addr, len, prot, flags, fd, offset);
    }
    assert(!addr && prot == (PROT_READ | PROT_WRITE) && changes % 3 == 0);
    if (++changes == fail_at)
        return MAP_FAILED;
    staging = __real_mmap(addr, len, prot, flags, fd, offset);
    assert(staging != live);
    return staging;
}

void *__real_mremap(void *addr, size_t len, size_t new_len, int flags, ...);
void *__wrap_mremap(void *addr, size_t len, size_t new_len, int flags, ...)
{
    assert(addr == staging && len == new_len && changes % 3 == 2);
    assert(flags == (MREMAP_MAYMOVE | MREMAP_FIXED));
    va_list ap;
    va_start(ap, flags);
    void *dst = va_arg(ap, void *);
    va_end(ap);
    assert(dst == live);
    return ++changes == fail_at ? MAP_FAILED : __real_mremap(addr, len, new_len, flags, dst);
}

int __real_mprotect(void *addr, size_t len, int prot);
int __wrap_mprotect(void *addr, size_t len, int prot)
{
    assert(addr == staging && prot == (PROT_READ | PROT_EXEC) && changes % 3 == 1);
    return ++changes == fail_at ? -1 : __real_mprotect(addr, len, prot);
}

void rl_crash_set_file(rl_crash_file_fn *fn) { (void)fn; }

static void fail_in_signal(int sig)
{
    (void)sig;
    rl_gdbtrap_arm(live);
}

static void check_report(const char *dir)
{
    DIR *d = opendir(dir);
    assert(d);
    struct dirent *entry;
    int reports = 0;
    while ((entry = readdir(d))) {
        if (strncmp(entry->d_name, "relift-stop-", 12))
            continue;
        char path[1200], text[512] = { 0 };
        assert(snprintf(path, sizeof path, "%s/%s", dir, entry->d_name) < (int)sizeof path);
        FILE *f = fopen(path, "r");
        assert(f && fread(text, 1, sizeof text - 1, f) && !fclose(f));
        assert(strstr(text, "relift stop report 1\nkind: signal stop\nsummary: relift: gdb: cannot quiesce") == text);
        assert(!unlink(path));
        reports++;
    }
    assert(!closedir(d));
    assert(reports == 1);
}

int main(void)
{
    char dir[1024];
    const char *tmp = getenv("TMPDIR");
    assert(snprintf(dir, sizeof dir, "%s/rl-signal-XXXXXX", tmp ? tmp : "/tmp") < (int)sizeof dir);
    assert(mkdtemp(dir) && !setenv("RELIFT_REPORT_DIR", dir, 1));
    rl_report_prepare();
    size_t len = (size_t)sysconf(_SC_PAGESIZE);
    uint8_t *p = mmap(NULL, len, PROT_READ | PROT_EXEC, MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
    assert(p != MAP_FAILED);
    live = p;
    uint32_t orig = rl_gdbtrap_arm(p);
    assert(!orig && *(uint32_t *)(void *)p && changes == 3);
    rl_gdbtrap_disarm(p, orig);
    assert(!*(uint32_t *)(void *)p && changes == 6);
    for (int i = 1; i <= 3; i++) {
        pid_t child = fork();
        assert(child >= 0);
        if (!child) {
            fail_at = changes + i;
            alarm(5);
            assert(signal(SIGUSR1, fail_in_signal) != SIG_ERR);
            assert(!raise(SIGUSR1));
            _exit(0);
        }
        int status;
        assert(waitpid(child, &status, 0) == child);
        assert(WIFEXITED(status) && WEXITSTATUS(status) == 70);
        check_report(dir);
    }
    assert(!rmdir(dir));
    return munmap(p, len);
}

#include "nvn_warm.c"
#include <errno.h>

FILE *__wrap_fopen(const char *path, const char *mode);

static char current[32] = "5368709120\n";

FILE *__wrap_fopen(const char *path, const char *mode)
{
    const char *text = NULL;
    (void)mode;
    if (!strcmp(path, "/proc/meminfo"))
        text = "MemAvailable: 67108864 kB\n";
    else if (!strcmp(path, "/proc/self/cgroup"))
        text = "0::/demo/jobs/leaf\n";
    else if (!strcmp(path, "/proc/self/mountinfo"))
        text = "48 46 0:29 /demo /fixture rw - cgroup2 cgroup2 rw\n";
    else if (!strcmp(path, "/fixture/jobs/leaf/cgroup.controllers"))
        text = "memory\n";
    else if (!strcmp(path, "/fixture/jobs/memory.max"))
        text = "9663676416\n";
    else if (!strcmp(path, "/fixture/jobs/memory.current"))
        text = current;
    else if (!strcmp(path, "/fixture/jobs/leaf/memory.max") || !strcmp(path, "/fixture/memory.max"))
        text = "max\n";
    if (!text) {
        errno = ENOENT;
        return NULL;
    }
    static char inputs[8][256];
    static unsigned i;
    char *input = inputs[i++ % 8];
    size_t len = strlen(text);
    memcpy(input, text, len + 1);
    return fmemopen(input, len, "r");
}

int main(void)
{
    unsetenv("RELIFT_WARM_THREADS");
    nvn_gate_init(NULL, 16, 2ull << 30);
    uint64_t headroom = G.src.avail();
    if (headroom != (4ull << 30) || worker_count(false) != 1) {
        fprintf(stderr, "parent cgroup headroom: got %llu bytes, %u workers; expected 4 GiB and 1 worker\n",
                (unsigned long long)headroom, worker_count(false));
        return 1;
    }
    if (setenv("RELIFT_WARM_THREADS", "64", 1) || worker_count(false) != 1) {
        fprintf(stderr, "an explicit worker count bypassed the parent cgroup limit\n");
        return 1;
    }
    strcpy(current, "9663676416\n");
    if (G.src.avail() != 1 || worker_count(false) != 1) {
        fprintf(stderr, "exhaustion must not be interpreted as unlimited headroom\n");
        return 1;
    }
    return 0;
}

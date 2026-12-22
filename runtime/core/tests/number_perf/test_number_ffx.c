#include "core.h"
#include "ffx.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static int retired;
static int fail_calloc, fail_malloc;
void *__real_malloc(size_t size);
void *__wrap_malloc(size_t size);
void *__wrap_malloc(size_t size)
{
    if (fail_malloc) return NULL;
    return __real_malloc(size);
}
void *__real_calloc(size_t n, size_t size);
void *__wrap_calloc(size_t n, size_t size);
void *__wrap_calloc(size_t n, size_t size)
{
    if (fail_calloc) return NULL;
    return __real_calloc(n, size);
}
void rl_log(int level, const char *tag, const char *fmt, ...)
{
    (void)level; (void)tag;
    if (strstr(fmt, "dumped evaluation")) retired++;
    va_list ap; va_start(ap, fmt); vprintf(fmt, ap); va_end(ap);
}
static void RLVK_CALL barrier(rlvk_handle a, rlvk_flags b, rlvk_flags c, rlvk_flags d, uint32_t e,
                              const rlvk_memory_barrier *f, uint32_t g, const void *h, uint32_t i,
                              const rlvk_image_memory_barrier *j)
{
    (void)a; (void)b; (void)c; (void)d; (void)e; (void)f; (void)g; (void)h; (void)i; (void)j;
}

int main(void)
{
    struct { const char *value; int status; const char *output; } cases[] = {
        { "1", 0, "evaluations 1 to 1" }, { "0-2", 2, "RELIFT_UPSCALER_DUMP" },
        { "0", 2, "RELIFT_UPSCALER_DUMP" },
        { "1-100", 0, "evaluations 1 to 100" },
        { "4294967295", 0, "evaluations 4294967295 to 4294967295" },
        { "", 2, "RELIFT_UPSCALER_DUMP" }, { "-1", 2, "RELIFT_UPSCALER_DUMP" },
        { "1x", 2, "RELIFT_UPSCALER_DUMP" }, { "1-", 2, "RELIFT_UPSCALER_DUMP" },
        { "1-2x", 2, "RELIFT_UPSCALER_DUMP" }, { "2-1", 2, "RELIFT_UPSCALER_DUMP" },
        { "4294967296", 2, "RELIFT_UPSCALER_DUMP" },
        { "18446744073709551616", 2, "RELIFT_UPSCALER_DUMP" },
        { "MISSING_COLON", 2, "RELIFT_UPSCALER_DUMP" },
        { "EMPTY_DIR", 2, "RELIFT_UPSCALER_DUMP" },
    };
    const char *tmp = getenv("TMPDIR"); if (!tmp || !*tmp) tmp = "/tmp";
    char dir[512]; snprintf(dir, sizeof dir, "%s/ffx-number-%ld", tmp, (long)getpid());
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        int fd[2]; if (pipe(fd)) return 1;
        pid_t pid = fork(); if (pid < 0) return 1;
        if (!pid) {
            close(fd[0]); dup2(fd[1], 1); dup2(fd[1], 2); close(fd[1]);
            char value[1024];
            if (!strcmp(cases[i].value, "MISSING_COLON")) snprintf(value, sizeof value, "%s", dir);
            else if (!strcmp(cases[i].value, "EMPTY_DIR")) snprintf(value, sizeof value, ":1");
            else snprintf(value, sizeof value, "%s:%s", dir, cases[i].value);
            setenv("RELIFT_UPSCALER_DUMP", value, 1);
            rl_ffx_dump *dump = rl_ffx_dump_new("test");
            if (!dump) _exit(4);
            rl_ffx_dump_free(dump, NULL);
            exit(0);
        }
        close(fd[1]); char out[1024] = {0}; ssize_t n = read(fd[0], out, sizeof out - 1); close(fd[0]);
        int status; waitpid(pid, &status, 0);
        if (n < 0 || !WIFEXITED(status) || WEXITSTATUS(status) != cases[i].status ||
            !strstr(out, cases[i].output) || (cases[i].status && !strstr(out, "4294967295"))) {
            fprintf(stderr, "case %s: status=%d output=%s\n", cases[i].value, status, out);
            rmdir(dir); return 1;
        }
    }
    for (int which = 0; which < 2; which++) {
        int fd[2]; if (pipe(fd)) return 1;
        pid_t pid = fork(); if (pid < 0) return 1;
        if (!pid) {
            close(fd[0]); dup2(fd[1], 2); close(fd[1]);
            char env[1024]; snprintf(env, sizeof env, "%s:1", dir);
            setenv("RELIFT_UPSCALER_DUMP", env, 1);
            fail_calloc = which == 0;
            fail_malloc = which == 1;
            rl_ffx_dump *dump = rl_ffx_dump_new("test");
            if (dump) rl_ffx_dump_free(dump, NULL);
            _exit(0);
        }
        close(fd[1]); char error[512] = {0}; ssize_t n = read(fd[0], error, sizeof error - 1); close(fd[0]);
        int status; waitpid(pid, &status, 0);
        if (n <= 0 || !WIFEXITED(status) || WEXITSTATUS(status) != 2 ||
            !strstr(error, "RELIFT_UPSCALER_DUMP") || !strstr(error, "allocat")) {
            fprintf(stderr, "%s failure: status=%d error=%s\n", which ? "malloc" : "calloc", status, error);
            rmdir(dir); return 1;
        }
    }
    char value[1024]; snprintf(value, sizeof value, "%s:1-20", dir);
    setenv("RELIFT_UPSCALER_DUMP", value, 1);
    rl_ffx_dump *dump = rl_ffx_dump_new("test");
    rl_ffx_vk vk = { .vkCmdPipelineBarrier = barrier };
    uint32_t render[2] = { 0, 0 }, constants = 0;
    if (!dump) return 1;
    for (int i = 0; i < 20; i++) rl_ffx_dump_record(dump, &vk, 0, NULL, 0, render, &constants, 0);
    rl_ffx_dump_retire(dump, &vk);
    rl_ffx_dump_free(dump, &vk);
    char manifest[1024]; snprintf(manifest, sizeof manifest, "%s/test-manifest.txt", dir);
    unlink(manifest); rmdir(dir);
    if (retired != 20) { fprintf(stderr, "retired %d instead of 20\n", retired); return 1; }
    puts("upscaler dump numeric environment: ok");
    return 0;
}

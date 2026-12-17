/**
 * @file spirvval.c
 * @brief See spirvval.h.
 */
#include "spirvval.h"

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

#include <stdio.h>
#include <stdlib.h>

#if defined(RL_CHECKS) && !defined(_WIN32) && !(defined(__APPLE__) && TARGET_OS_IPHONE)
#if defined(__linux__) && !defined(__ANDROID__)
#include "core.h"
#include "relift/datacheck.h"
#include <fcntl.h>
#include <limits.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static bool unchanged(int fd, const struct stat *a)
{
    struct stat b;
    return fstat(fd, &b) == 0 && a->st_size == b.st_size && a->st_mtim.tv_sec == b.st_mtim.tv_sec &&
           a->st_mtim.tv_nsec == b.st_mtim.tv_nsec && a->st_ctim.tv_sec == b.st_ctim.tv_sec &&
           a->st_ctim.tv_nsec == b.st_ctim.tv_nsec;
}

/** @brief Accept only a direct native executable with no shell syntax; pin the file across hashing and execution. */
static int cache_key(const char *cmd, const uint32_t *w, size_t bytes, char path[PATH_MAX], char pinned[128],
                     struct stat *identity)
{
    const char *dir = getenv(RL_SPIRV_VAL_CACHE_ENV);
    size_t len = strspn(cmd, "/abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-+");
    struct stat dir_stat;
    if (!dir || !*dir || *cmd != '/' || !len || len >= PATH_MAX ||
        (cmd[len] && strcmp(cmd + len, " --target-env vulkan1.3 -")) ||
        stat(dir, &dir_stat) != 0 || !S_ISDIR(dir_stat.st_mode) || dir_stat.st_uid != geteuid() ||
        (dir_stat.st_mode & (S_IWGRP | S_IWOTH)))
        return -1;
    char exe[PATH_MAX];
    memcpy(exe, cmd, len);
    exe[len] = '\0';
    int fd = open(exe, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0)
        return -1;
    char fd_path[64], binary_key[65], cmd_key[65], module_key[65], magic[4];
    snprintf(fd_path, sizeof fd_path, "/proc/%ld/fd/%d", (long)getpid(), fd);
    if (fstat(fd, identity) != 0 || !S_ISREG(identity->st_mode) || access(fd_path, X_OK) != 0 ||
        pread(fd, magic, sizeof magic, 0) != sizeof magic || memcmp(magic, "\177ELF", sizeof magic) ||
        rl_data_sha256_file(fd_path, binary_key) != 0 || !unchanged(fd, identity)) {
        close(fd);
        return -1;
    }
    rl_data_sha256(cmd, strlen(cmd), cmd_key);
    rl_data_sha256(w, bytes, module_key);
    int need = snprintf(path, PATH_MAX, "%s/v1-%s-%s-%s.spv", dir, binary_key, cmd_key, module_key);
    if (need < 0 || need >= PATH_MAX) {
        close(fd);
        return -1;
    }
    snprintf(pinned, 128, "%s%s", fd_path, cmd + len);
    return fd;
}

static bool cache_hit(const char *path, const void *data, size_t bytes)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW);
    if (fd < 0)
        return false;
    struct stat st;
    FILE *f = NULL;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || (uintmax_t)st.st_size != bytes || !(f = fdopen(fd, "rb"))) {
        close(fd);
        return false;
    }
    const unsigned char *w = data;
    unsigned char buf[4096];
    while (bytes) {
        size_t take = bytes < sizeof buf ? bytes : sizeof buf;
        if (fread(buf, 1, take, f) != take || memcmp(w, buf, take))
            break;
        w += take;
        bytes -= take;
    }
    bool match = !bytes && fgetc(f) == EOF && feof(f) && !ferror(f);
    return fclose(f) == 0 && match;
}
#endif

void rl_spirv_check(const uint32_t *w, size_t n, const char *what)
{
    const char *cmd = getenv(RL_SPIRV_VAL_ENV);
    if (!cmd || !*cmd || !w || !n)
        return;
    const char *run = cmd;
#if defined(__linux__) && !defined(__ANDROID__)
    char path[PATH_MAX], pinned[128];
    struct stat identity;
    const size_t bytes = n <= SIZE_MAX / sizeof *w ? n * sizeof *w : 0;
    int fd = bytes ? cache_key(cmd, w, bytes, path, pinned, &identity) : -1;
    if (fd >= 0) {
        if (cache_hit(path, w, bytes) && unchanged(fd, &identity)) {
            close(fd);
            return;
        }
        run = pinned;
    }
#endif
    fflush(stdout);
    fflush(stderr);
    FILE *p = popen(run, "w");
    if (!p) {
        fprintf(stderr, "[relift error spirv] cannot start the SPIR-V validator %s\n", cmd);
        abort();
    }
    size_t put = fwrite(w, sizeof *w, n, p);
    int st = pclose(p);
    if (put != n || st != 0) {
        fprintf(stderr, "[relift error spirv] %s is not valid SPIR-V (%zu words; %s rejected it, status %d)\n",
                what ? what : "a module", n, cmd, st);
        abort();
    }
#if defined(__linux__) && !defined(__ANDROID__)
    if (fd >= 0) {
        if (unchanged(fd, &identity)) {
            char tmp[PATH_MAX + 64];
            FILE *f = rl_file_save_begin(path, tmp, sizeof tmp);
            if (f)
                rl_file_save_end(f, tmp, path, fwrite(w, 1, bytes, f) == bytes);
        }
        close(fd);
    }
#endif
}
#else
void rl_spirv_check(const uint32_t *w, size_t n, const char *what)
{
    (void)w;
    (void)n;
    (void)what;
}
#endif

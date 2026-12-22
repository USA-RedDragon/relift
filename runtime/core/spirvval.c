/**
 * @file spirvval.c
 * @brief See spirvval.h.
 */
#include "spirvval.h"
#include <relift/finish.h>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

#include <stdio.h>
#include <stdlib.h>

#if defined(RL_CHECKS) && !defined(_WIN32) && !(defined(__APPLE__) && TARGET_OS_IPHONE)
static rl_spirv_validator validator;
#endif

void rl_spirv_set_validator(rl_spirv_validator fn)
{
#if defined(RL_CHECKS) && !defined(_WIN32) && !(defined(__APPLE__) && TARGET_OS_IPHONE)
    __atomic_store_n(&validator, fn, __ATOMIC_RELEASE);
#else
    (void)fn;
#endif
}

#if defined(RL_CHECKS) && !defined(_WIN32) && !(defined(__APPLE__) && TARGET_OS_IPHONE)
#if defined(__linux__) && !defined(__ANDROID__)
#include "core.h"
#include "relift/datacheck.h"
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <spawn.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/xattr.h>
#include <unistd.h>

static const char safe_path_chars[] = "/abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-+";

static bool same_file(const struct stat *a, const struct stat *b)
{
    return a->st_dev == b->st_dev && a->st_ino == b->st_ino && a->st_size == b->st_size &&
           a->st_mtim.tv_sec == b->st_mtim.tv_sec && a->st_mtim.tv_nsec == b->st_mtim.tv_nsec &&
           a->st_ctim.tv_sec == b->st_ctim.tv_sec && a->st_ctim.tv_nsec == b->st_ctim.tv_nsec;
}

static bool unchanged(int fd, const struct stat *a)
{
    struct stat b;
    return fstat(fd, &b) == 0 && same_file(a, &b);
}

typedef struct dependency {
    struct dependency *next;
    struct stat identity;
    char path[];
} dependency;

static void free_dependencies(dependency *deps)
{
    while (deps) {
        dependency *next = deps->next;
        free(deps);
        deps = next;
    }
}

static bool dependencies_unchanged(const dependency *deps)
{
    for (; deps; deps = deps->next) {
        struct stat st;
        if (stat(deps->path, &st) != 0 || !same_file(&deps->identity, &st))
            return false;
    }
    return true;
}

static bool hash_dependency(const char *path, dependency **deps, char key[65])
{
    size_t len = strlen(path);
    dependency *dep = malloc(sizeof *dep + len + 1);
    if (!dep)
        return false;
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    char fd_path[64], content[65], path_hash[65], manifest[193];
    snprintf(fd_path, sizeof fd_path, "/proc/%ld/fd/%d", (long)getpid(), fd);
    bool ok = fd >= 0 && fstat(fd, &dep->identity) == 0 && S_ISREG(dep->identity.st_mode) &&
              rl_data_sha256_file(fd_path, content) == 0 && unchanged(fd, &dep->identity);
    if (fd >= 0)
        close(fd);
    if (!ok) {
        free(dep);
        return false;
    }
    memcpy(dep->path, path, len + 1);
    dep->next = *deps;
    *deps = dep;
    rl_data_sha256(path, len, path_hash);
    snprintf(manifest, sizeof manifest, "%s%s%s", key, path_hash, content);
    rl_data_sha256(manifest, 192, key);
    return true;
}

/* Use the ELF's own glibc interpreter, not the host shell's or a list of guessed DSO paths. */
static bool validator_loader(int fd, const struct stat *exe, char interp[128])
{
#if UINTPTR_MAX == UINT64_MAX
    Elf64_Ehdr eh;
    Elf64_Phdr ph;
    Elf64_Dyn dynamic[256];
    const unsigned char elf_class = ELFCLASS64;
#else
    Elf32_Ehdr eh;
    Elf32_Phdr ph;
    Elf32_Dyn dynamic[256];
    const unsigned char elf_class = ELFCLASS32;
#endif
    const uint16_t endian = 1;
    const unsigned char elf_data = *(const unsigned char *)&endian ? ELFDATA2LSB : ELFDATA2MSB;
    if (pread(fd, &eh, sizeof eh, 0) != sizeof eh || memcmp(eh.e_ident, ELFMAG, SELFMAG) ||
        eh.e_ident[EI_CLASS] != elf_class || eh.e_ident[EI_DATA] != elf_data ||
        eh.e_phentsize != sizeof ph || !eh.e_phnum || eh.e_phnum > 128 ||
        eh.e_phoff > (uintmax_t)exe->st_size || eh.e_phnum * sizeof ph > (uintmax_t)exe->st_size - eh.e_phoff)
        return false;
    bool found = false;
    for (unsigned i = 0; i < eh.e_phnum; i++) {
        if (pread(fd, &ph, sizeof ph, (off_t)(eh.e_phoff + i * sizeof ph)) != sizeof ph)
            return false;
        if (ph.p_type != PT_INTERP && ph.p_type != PT_DYNAMIC)
            continue;
        if (ph.p_offset > (uintmax_t)exe->st_size || ph.p_filesz > (uintmax_t)exe->st_size - ph.p_offset)
            return false;
        if (ph.p_type == PT_INTERP) {
            if (found || ph.p_filesz < 2 || ph.p_filesz > 128 ||
                pread(fd, interp, ph.p_filesz, (off_t)ph.p_offset) != (ssize_t)ph.p_filesz ||
                strnlen(interp, ph.p_filesz) != ph.p_filesz - 1)
                return false;
            found = true;
        } else {
            /* ELF audit hooks can change resolution and are not part of --list's ordinary DSO list. */
            if (!ph.p_filesz || ph.p_filesz > sizeof dynamic || ph.p_filesz % sizeof *dynamic ||
                pread(fd, dynamic, ph.p_filesz, (off_t)ph.p_offset) != (ssize_t)ph.p_filesz)
                return false;
            for (size_t j = 0; j < ph.p_filesz / sizeof *dynamic && dynamic[j].d_tag != DT_NULL; j++)
                if (dynamic[j].d_tag == DT_AUDIT || dynamic[j].d_tag == DT_DEPAUDIT)
                    return false;
        }
    }
    return found && (!strcmp(interp, "/lib64/ld-linux-x86-64.so.2") ||
                     !strcmp(interp, "/lib/ld-linux-aarch64.so.1") || !strcmp(interp, "/lib/ld-linux.so.2"));
}

/* glibc writes one diagnostic record per writev. Preserve the write boundaries: raw LF in an ELF
 * name is legal and must never be interpreted as two records. Unsupported probe output is uncached. */
static int open_loader_list(const char *interp, char *resolved, pid_t *pid)
{
    int fds[2];
    if (pipe2(fds, O_CLOEXEC | O_DIRECT) != 0)
        return -1;
    if (fds[0] <= STDERR_FILENO || fds[1] <= STDERR_FILENO) {
        close(fds[0]);
        close(fds[1]);
        return -1;
    }
    posix_spawn_file_actions_t actions;
    int rc = posix_spawn_file_actions_init(&actions);
    if (!rc) {
        char *const argv[] = {(char *)interp, "--list", resolved, NULL};
        rc = posix_spawn_file_actions_adddup2(&actions, fds[1], STDOUT_FILENO);
        if (!rc)
            rc = posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
        if (!rc)
            rc = posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
        if (!rc)
            rc = posix_spawn(pid, interp, &actions, NULL, argv, environ);
        posix_spawn_file_actions_destroy(&actions);
    }
    close(fds[1]);
    if (!rc)
        return fds[0];
    close(fds[0]);
    return -1;
}

static bool hash_dependencies(int fd, const char *fd_path, const struct stat *exe, dependency **deps, char key[65])
{
    /* Other loader settings can inject objects, change bindings, or make the listing incomplete. */
    for (const char *const *var = (const char *const *)environ; *var; var++)
        if ((!strncmp(*var, "LD_", 3) && strncmp(*var, "LD_LIBRARY_PATH=", 16)) ||
            !strncmp(*var, "GLIBC_TUNABLES=", 15))
            return false;
    const char *library_path = getenv("LD_LIBRARY_PATH");
    if (library_path && strpbrk(library_path, "\r\n\t"))
        return false;
    /* Libraries can observe the search path even when it doesn't change which files are loaded.
     * Hash the terminator when set so an empty value differs from an unset value. */
    char env_key[65], manifest[129];
    rl_data_sha256(library_path ? library_path : "", library_path ? strlen(library_path) + 1 : 0, env_key);
    snprintf(manifest, sizeof manifest, "%s%s", key, env_key);
    rl_data_sha256(manifest, 128, key);
    struct stat st;
    if (lstat("/etc/ld.so.preload", &st) == 0 || errno != ENOENT || getuid() != geteuid() || getgid() != getegid() ||
        (exe->st_mode & (S_ISUID | S_ISGID)) || fgetxattr(fd, "security.capability", NULL, 0) >= 0 ||
        (errno != ENODATA && errno != ENOTSUP))
        return false;
    char interp[128], resolved[PATH_MAX];
    ssize_t len = readlink(fd_path, resolved, sizeof resolved);
    if (len <= 0 || len >= (ssize_t)sizeof resolved)
        return false;
    resolved[len] = '\0';
    if (*resolved != '/' || strspn(resolved, safe_path_chars) != (size_t)len || stat(resolved, &st) != 0 ||
        !same_file(exe, &st) || !validator_loader(fd, exe, interp) || stat(interp, &st) != 0 || st.st_uid != 0 ||
        (st.st_mode & (S_IWGRP | S_IWOTH)) || !hash_dependency(interp, deps, key))
        return false;

    /* glibc gets $ORIGIN from the real executable path on native exec, including exec through /proc/fd. */
    pid_t pid;
    int list = open_loader_list(interp, resolved, &pid);
    if (list < 0)
        return false;
    char line[PIPE_BUF + 1];
    unsigned count = 0;
    bool ok = true, saw_interp = false;
    while (ok) {
        ssize_t got = read(list, line, PIPE_BUF);
        if (!got)
            break;
        if (got < 0 && errno == EINTR)
            continue;
        /* PIPE_BUF or larger writes can be split across packets. Reject full-size packets. */
        if (got < 0 || got >= PIPE_BUF || line[got - 1] != '\n' || memchr(line, '\n', got - 1) ||
            memchr(line, '\0', got)) {
            ok = false;
            break;
        }
        line[got] = '\0';
        /* Exactly one leading tab is loader framing, not part of a pathname. */
        char *path = line + 1;
        char *last = strrchr(path, ' ');
        if (line[0] != '\t' || !last || strncmp(last, " (0x", 4) || ++count > 128) {
            ok = false;
            break;
        }
        size_t hex = strspn(last + 4, "0123456789abcdefABCDEF");
        if (!hex || strcmp(last + 4 + hex, ")\n")) {
            ok = false;
            break;
        }
        *last = '\0';
        if (count == 1 && (!strcmp(path, "linux-vdso.so.1") || !strcmp(path, "linux-gate.so.1")))
            continue; /* The kernel's virtual DSO has no backing file. */
        const size_t name_len = strspn(path, safe_path_chars + 1); /* A SONAME here cannot contain '/'. */
        bool named = !strncmp(path + name_len, " => ", 4);
        if (named) {
            /* A bare DT_NEEDED pathname may itself look like "soname => /path".
             * Do not split if the unsplit spelling could be a real path in the loader's cwd. */
            if (!name_len || lstat(path, &st) == 0 || (errno != ENOENT && errno != ENOTDIR)) {
                ok = false;
                break;
            }
            path += name_len + 4;
        }
        if (!strcmp(path, interp)) {
            ok = !saw_interp;
            saw_interp = true; /* Already fingerprinted before invoking the probe. */
        } else {
            ok = named && *path == '/' && strlen(path) < PATH_MAX && !path[strspn(path, safe_path_chars)] &&
                 hash_dependency(path, deps, key);
        }
    }
    close(list);
    int status;
    pid_t exited;
    do {
        exited = waitpid(pid, &status, 0);
    } while (exited < 0 && errno == EINTR);
    return ok && saw_interp && exited == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0 &&
           stat(resolved, &st) == 0 && same_file(exe, &st) && dependencies_unchanged(*deps);
}

/** @brief Accept only a direct native executable with no shell syntax; pin the file across hashing and execution. */
static int cache_key(const char *cmd, const uint32_t *w, size_t bytes, char path[PATH_MAX], char pinned[128],
                     struct stat *identity, dependency **deps)
{
    const char *dir = getenv(RL_SPIRV_VAL_CACHE_ENV);
    size_t len = strspn(cmd, safe_path_chars);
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
    char fd_path[64], validator_key[65], cmd_key[65], module_key[65];
    snprintf(fd_path, sizeof fd_path, "/proc/%ld/fd/%d", (long)getpid(), fd);
    if (fstat(fd, identity) != 0 || !S_ISREG(identity->st_mode) || access(fd_path, X_OK) != 0 ||
        rl_data_sha256_file(fd_path, validator_key) != 0 || !hash_dependencies(fd, fd_path, identity, deps, validator_key) ||
        !unchanged(fd, identity)) {
        close(fd);
        return -1;
    }
    rl_data_sha256(cmd, strlen(cmd), cmd_key);
    rl_data_sha256(w, bytes, module_key);
    int need = snprintf(path, PATH_MAX, "%s/v4-%s-%s-%s.spv", dir, validator_key, cmd_key, module_key);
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
    rl_spirv_validator validate = __atomic_load_n(&validator, __ATOMIC_ACQUIRE);
    if (validate) {
        char msg[1024] = {0};
        rl_spirv_status status = validate(w, n, cmd, msg, sizeof msg);
        if (status == RL_SPIRV_VALID)
            return;
        if (status == RL_SPIRV_INVALID) {
            fprintf(stderr, "[relift error spirv] %s is not valid SPIR-V (%zu words): %s\n",
                    what ? what : "a module", n, msg);
            rl_stop("spirv", "%s is not valid SPIR-V (%zu words): %s", what ? what : "a module", n, msg);
        }
    }
    const char *run = cmd;
#if defined(__linux__) && !defined(__ANDROID__)
    char path[PATH_MAX], pinned[128];
    struct stat identity;
    const size_t bytes = n <= SIZE_MAX / sizeof *w ? n * sizeof *w : 0;
    dependency *deps = NULL;
    int fd = bytes ? cache_key(cmd, w, bytes, path, pinned, &identity, &deps) : -1;
    if (fd >= 0) {
        if (cache_hit(path, w, bytes) && unchanged(fd, &identity) && dependencies_unchanged(deps)) {
            free_dependencies(deps);
            close(fd);
            return;
        }
        run = pinned;
    } else {
        free_dependencies(deps);
    }
#endif
    fflush(stdout);
    fflush(stderr);
    FILE *p = popen(run, "w");
    if (!p) {
        fprintf(stderr, "[relift error spirv] cannot start the SPIR-V validator %s\n", cmd);
        rl_stop("spirv", "cannot start the SPIR-V validator %s", cmd);
    }
    size_t put = fwrite(w, sizeof *w, n, p);
    int st = pclose(p);
    if (put != n || st != 0) {
        fprintf(stderr, "[relift error spirv] %s is not valid SPIR-V (%zu words; %s rejected it, status %d)\n",
                what ? what : "a module", n, cmd, st);
        rl_stop("spirv", "%s is not valid SPIR-V (%zu words; %s rejected it, status %d)",
                what ? what : "a module", n, cmd, st);
    }
#if defined(__linux__) && !defined(__ANDROID__)
    if (fd >= 0) {
        /* A new higher-priority DSO can change resolution without touching any of the old paths. */
        char after[PATH_MAX], unused[128];
        struct stat after_identity;
        dependency *after_deps = NULL;
        int after_fd = cache_key(cmd, w, bytes, after, unused, &after_identity, &after_deps);
        if (after_fd >= 0 && !strcmp(path, after) && unchanged(fd, &identity) && dependencies_unchanged(deps) &&
            unchanged(after_fd, &after_identity) && dependencies_unchanged(after_deps)) {
            rl_file_save save;
            FILE *f = rl_file_save_begin(&save, path, NULL);
            if (f)
                (void)rl_file_save_end(&save, fwrite(w, 1, bytes, f) == bytes);
        }
        if (after_fd >= 0)
            close(after_fd);
        free_dependencies(after_deps);
        free_dependencies(deps);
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
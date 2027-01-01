/**
 * @file runner.c
 * @brief Test runner and the fault probes. Usage: <layer>_tests [substring...].
 * Set RELIFT_TEST_NOFORK=1 to run tests in one process (for a debugger).
 *
 * Each test runs in a child. On Linux, after the run, an NVIDIA Xid in the kernel log (a GPU fault the driver
 * reports and the test does not see) fails the test whose child it named or in whose time it fell (xid_check).
 * On Apple hosts the child is a new process
 * running only that test (RELIFT_TEST_ONE names it), not a fork: a forked
 * child cannot reach XPC services such as Metal's shader compiler. Windows,
 * which has no fork, runs each test the same way, and the parent ends a
 * child that runs past 60 s.
 */
#include "runner.h"

#include "spirvval.h"

#if defined(RL_TEST_SPIRV_TOOLS)
#include <spirv-tools/libspirv.h>
#endif
#include "vkdev.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#if defined(__linux__) && !defined(__ANDROID__)
#include <ftw.h>
#endif
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#if defined(_WIN32)
#include <direct.h>
#include <io.h>
#include <process.h>
#include <windows.h>
#else
#include <sys/wait.h>
#endif
#include <time.h>
#include <unistd.h>

#if defined(_WIN32)
/** @brief The test temporary directory: TMPDIR when it is an absolute path, else the user's temporary directory. */
const char *t_tmpdir(void)
{
    static char dir[MAX_PATH + 1];
    const char *env = getenv("TMPDIR");
    if (env && (env[0] == '/' || env[0] == '\\' || (env[0] && env[1] == ':')))
        return env;
    if (!dir[0]) {
        DWORD n = GetTempPathA(sizeof dir, dir);
        if (n == 0 || n >= sizeof dir)
            strcpy(dir, ".");
        else if (n > 3 && (dir[n - 1] == '\\' || dir[n - 1] == '/'))
            dir[n - 1] = 0;
    }
    return dir;
}

/** @brief Fills the trailing XXXXXX of path from a counter and the process and time, as mkdtemp does. */
static bool fill_template(char *path, unsigned attempt)
{
    size_t n = strlen(path);
    if (n < 6 || strcmp(path + n - 6, "XXXXXX"))
        return false;
    static const char digits[] = "abcdefghijklmnopqrstuvwxyz0123456789";
    unsigned long long v = ((unsigned long long)GetCurrentProcessId() << 32) ^ GetTickCount64() ^ ((unsigned long long)attempt * 2654435761u);
    for (int i = 0; i < 6; i++) {
        path[n - 6 + i] = digits[v % 36];
        v /= 36;
    }
    return true;
}

static char *win_mkdtemp(char *path)
{
    char tmpl[MAX_PATH * 4];
    snprintf(tmpl, sizeof tmpl, "%s", path);
    for (unsigned attempt = 0; attempt < 1000; attempt++) {
        snprintf(path, strlen(tmpl) + 1, "%s", tmpl);
        if (!fill_template(path, attempt)) {
            errno = EINVAL;
            return NULL;
        }
        if (_mkdir(path) == 0)
            return path;
        if (errno != EEXIST)
            return NULL;
    }
    return NULL;
}

static int win_mkstemp(char *path)
{
    char tmpl[MAX_PATH * 4];
    snprintf(tmpl, sizeof tmpl, "%s", path);
    for (unsigned attempt = 0; attempt < 1000; attempt++) {
        snprintf(path, strlen(tmpl) + 1, "%s", tmpl);
        if (!fill_template(path, attempt)) {
            errno = EINVAL;
            return -1;
        }
        int fd = _open(path, _O_CREAT | _O_EXCL | _O_RDWR | _O_BINARY, 0600);
        if (fd >= 0 || errno != EEXIST)
            return fd;
    }
    return -1;
}
#define mkdtemp win_mkdtemp
#define mkstemp win_mkstemp

#else
const char *t_tmpdir(void)
{
    const char *dir = getenv("TMPDIR");
    return dir && dir[0] == '/' ? dir : "/tmp";
}
#endif

#if defined(_WIN32)
int t_remove_tree(const char *path)
{
    char pattern[MAX_PATH * 2];
    snprintf(pattern, sizeof pattern, "%s\\*", path);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE)
        return -1;
    int rc = 0;
    do {
        if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, ".."))
            continue;
        char child[MAX_PATH * 2];
        snprintf(child, sizeof child, "%s\\%s", path, fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ? t_remove_tree(child) != 0 : !RemoveDirectoryA(child))
                rc = -1;
        } else if (!DeleteFileA(child) && (SetFileAttributesA(child, FILE_ATTRIBUTE_NORMAL), !DeleteFileA(child))) {
            rc = -1;
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    if (!RemoveDirectoryA(path))
        rc = -1;
    return rc;
}
#else
int t_remove_tree(const char *path)
{
    DIR *d = opendir(path);
    if (!d)
        return -1;
    int rc = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
            continue;
        char child[4096];
        struct stat st;
        snprintf(child, sizeof child, "%s/%s", path, e->d_name);
        if (lstat(child, &st) != 0)
            rc = -1;
        else if (S_ISDIR(st.st_mode) ? t_remove_tree(child) != 0 : unlink(child) != 0)
            rc = -1;
    }
    closedir(d);
    return rmdir(path) == 0 ? rc : -1;
}
#endif

static bool temp_path(char *path, size_t size, const char *base, const char *tmpl)
{
    int n = snprintf(path, size, "%s/%s", base, tmpl);
    if (n >= 0 && (size_t)n < size)
        return true;
    errno = ENAMETOOLONG;
    return false;
}

bool t_mkdtemp(char *path, size_t size, const char *tmpl)
{
    return temp_path(path, size, t_tmpdir(), tmpl) && mkdtemp(path) != NULL;
}

int t_mkstemp(char *path, size_t size, const char *tmpl)
{
    return temp_path(path, size, t_tmpdir(), tmpl) ? mkstemp(path) : -1;
}

#if defined(__linux__) && !defined(__ANDROID__)
static int remove_test_data_entry(const char *path, const struct stat *st, int flags, struct FTW *ftw)
{
    (void)st;
    (void)flags;
    (void)ftw;
    return remove(path);
}

static char g_test_data[PATH_MAX];
static pid_t g_test_data_owner;

static void remove_test_data(void)
{
    /* A forked test can call exit; only the runner owns the shared directory. */
    if (getpid() == g_test_data_owner && nftw(g_test_data, remove_test_data_entry, 16, FTW_DEPTH | FTW_PHYS))
        perror("removing relift test data");
}

static bool isolate_test_data(void)
{
    char parent[PATH_MAX];
    if (!realpath(t_tmpdir(), parent))
        return false;
    int n = snprintf(g_test_data, sizeof g_test_data, "%s/relift-test-data.XXXXXX", parent);
    if (n < 0 || (size_t)n >= sizeof g_test_data || !mkdtemp(g_test_data))
        return false;
    g_test_data_owner = getpid();
    if (atexit(remove_test_data) != 0) {
        remove_test_data();
        return false;
    }
    /* Host library loading can initialize the driver cache in any test. Keep
     * both it and settings out of the user's data directory from startup. */
    return setenv("XDG_DATA_HOME", g_test_data, 1) == 0;
}
#endif

#if defined(__APPLE__)
#include <mach-o/dyld.h>
#include <spawn.h>
extern char **environ;
#endif

#define ONE_ENV "RELIFT_TEST_ONE"
#if defined(__APPLE__) || defined(_WIN32)
#define WORKER_ARG "--relift-test-worker"
#endif
#define STAGED_ENV "RELIFT_TEST_STAGED_EXE"
#define FIXTURE_ENV "RELIFT_TEST_FIXTURE_ROOT"

bool t_staged_exe(const char *test)
{
    const char *staged = getenv(STAGED_ENV);
    return staged && !strcmp(staged, test);
}

static bool copy_exe(const char *from, const char *to)
{
    FILE *in = fopen(from, "rb");
    if (!in)
        return false;
    FILE *out = fopen(to, "wb");
    bool ok = out != NULL;
    char buf[64 * 1024];
    for (size_t n; ok && (n = fread(buf, 1, sizeof buf, in)) != 0;)
        ok = fwrite(buf, 1, n, out) == n;
    ok = ok && !ferror(in);
    fclose(in);
    if (out && fclose(out) != 0)
        ok = false;
    return ok && chmod(to, 0700) == 0;
}

#if defined(_WIN32)
/** @brief Removes everything under path; a directory link or junction is removed itself, never what it points to. */
static int clear_tree(const char *path)
{
    char pattern[MAX_PATH * 4];
    snprintf(pattern, sizeof pattern, "%s\\*", path);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE)
        return GetLastError() == ERROR_FILE_NOT_FOUND ? 0 : -1;
    int rc = 0;
    do {
        if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, ".."))
            continue;
        char child[MAX_PATH * 4];
        snprintf(child, sizeof child, "%s\\%s", path, fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_READONLY)
            SetFileAttributesA(child, fd.dwFileAttributes & ~(DWORD)FILE_ATTRIBUTE_READONLY);
        bool dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        bool link = (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
        if (dir && !link && clear_tree(child) != 0)
            rc = -1;
        if (dir ? !RemoveDirectoryA(child) : !DeleteFileA(child))
            rc = -1;
    } while (rc == 0 && FindNextFileA(h, &fd));
    FindClose(h);
    return rc;
}

static t_scoped_dir g_fixture_dir;

/** @brief Whether path is a directory under the fixture root, which the parent removes whole after the last test. */
static bool in_fixture_root(const char *path)
{
    size_t n = strlen(g_fixture_dir.path);
    return n && !strncmp(path, g_fixture_dir.path, n) && (path[n] == '\\' || path[n] == '/');
}

bool t_scoped_dir_make(t_scoped_dir *dir, const char *tmpl)
{
    bool made = g_fixture_dir.path[0] && dir != &g_fixture_dir ? temp_path(dir->path, sizeof dir->path, g_fixture_dir.path, tmpl) && mkdtemp(dir->path) != NULL
                                                               : t_mkdtemp(dir->path, sizeof dir->path, tmpl);
    if (!made)
        return false;
    dir->fd = 0;
    return true;
}

/**
 * @brief Removes the directory. Windows removes neither the working directory nor a file a process holds open, so
 * the working directory moves out first; what the test's own open descriptors still hold is left in the fixture
 * root, which the parent removes once the test's process has ended.
 */
void t_scoped_dir_cleanup(t_scoped_dir *dir)
{
    if (dir->fd < 0)
        return;
    char cwd[PATH_MAX];
    size_t n = strlen(dir->path);
    if (_getcwd(cwd, sizeof cwd) && !strncmp(cwd, dir->path, n) && (cwd[n] == 0 || cwd[n] == '\\' || cwd[n] == '/'))
        _chdir(t_tmpdir());
    if ((clear_tree(dir->path) != 0 || !RemoveDirectoryA(dir->path)) && !in_fixture_root(dir->path))
        t_fail(__FILE__, __LINE__, "remove owned scratch directory", 0, 0, 0);
    dir->fd = -1;
}
#else
/* Remove children through directory handles, never through a symlink. */
static int clear_staged_dir(int fd)
{
    int scan = dup(fd);
    if (scan < 0)
        return -1;
    DIR *d = fdopendir(scan);
    if (!d) {
        close(scan);
        return -1;
    }
    int rc = 0;
    rewinddir(d);
    for (;;) {
        errno = 0;
        struct dirent *entry = readdir(d);
        if (!entry) {
            if (errno)
                rc = -1;
            break;
        }
        const char *name = entry->d_name;
        if (!strcmp(name, ".") || !strcmp(name, ".."))
            continue;
        struct stat st;
        if (fstatat(fd, name, &st, AT_SYMLINK_NOFOLLOW) != 0) {
            rc = -1;
            break;
        }
        if (S_ISDIR(st.st_mode)) {
            int child = openat(fd, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            struct stat opened, current;
            if (child < 0) {
                rc = -1;
                break;
            }
            if (fstat(child, &opened) != 0 || opened.st_dev != st.st_dev || opened.st_ino != st.st_ino ||
                clear_staged_dir(child) != 0 || fstatat(fd, name, &current, AT_SYMLINK_NOFOLLOW) != 0 ||
                current.st_dev != opened.st_dev || current.st_ino != opened.st_ino ||
                unlinkat(fd, name, AT_REMOVEDIR) != 0)
                rc = -1;
            close(child);
        } else if (unlinkat(fd, name, 0) != 0) {
            rc = -1;
        }
        if (rc)
            break;
    }
    if (closedir(d) != 0)
        rc = -1;
    return rc;
}

bool t_scoped_dir_make(t_scoped_dir *dir, const char *tmpl)
{
    if (!t_mkdtemp(dir->path, sizeof dir->path, tmpl))
        return false;
    dir->fd = open(dir->path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dir->fd < 0) {
        int error = errno;
        (void)rmdir(dir->path);
        errno = error;
        return false;
    }
    return true;
}

void t_scoped_dir_cleanup(t_scoped_dir *dir)
{
    if (dir->fd < 0)
        return;
    struct stat held, current;
    /* POSIX cannot rmdir by handle: a swap after the last check can remove only an empty directory at this exact
     * path in the test's own TMPDIR. The staged-executable cleanup below has the same limit. */
    if (fstat(dir->fd, &held) != 0 || lstat(dir->path, &current) != 0 || held.st_dev != current.st_dev ||
        held.st_ino != current.st_ino || clear_staged_dir(dir->fd) != 0 || lstat(dir->path, &current) != 0 ||
        held.st_dev != current.st_dev || held.st_ino != current.st_ino || rmdir(dir->path) != 0)
        t_fail(__FILE__, __LINE__, "remove owned scratch directory", 0, 0, 0);
    close(dir->fd);
    dir->fd = -1;
}
#endif

static t_scoped_dir g_fixture_dir = { .fd = -1 };
static pid_t g_fixture_owner;

bool t_fixture_mkdtemp(char *path, size_t size, const char *tmpl)
{
    return g_fixture_dir.path[0] && temp_path(path, size, g_fixture_dir.path, tmpl) && mkdtemp(path) != NULL;
}

static void remove_fixture_root(void)
{
    if (getpid() == g_fixture_owner)
        t_scoped_dir_cleanup(&g_fixture_dir);
}

static bool init_fixture_root(void)
{
#if defined(__APPLE__) || defined(_WIN32)
    const char *only = getenv(ONE_ENV);
    const char *borrowed = getenv(FIXTURE_ENV);
#if defined(_WIN32)
    if (only && *only && borrowed && borrowed[0]) {
#else
    if (only && *only && borrowed && borrowed[0] == '/') {
#endif
        size_t n = strlen(borrowed);
        if (n >= sizeof g_fixture_dir.path)
            return false;
        memcpy(g_fixture_dir.path, borrowed, n + 1);
        return true;
    }
#endif
    if (!t_scoped_dir_make(&g_fixture_dir, "relift-test-fixtures.XXXXXX"))
        return false;
    g_fixture_owner = getpid();
    if (atexit(remove_fixture_root) != 0) {
        remove_fixture_root();
        return false;
    }
    return true;
}

#if defined(_WIN32)
int t_run_staged_exe(const char *test)
{
    char self[PATH_MAX], dir[PATH_MAX], exe[PATH_MAX + 16];
    if (!rl_exe_self(self, sizeof self) || !t_mkdtemp(dir, sizeof dir, "relift-test-exe-XXXXXX"))
        return -1;
    snprintf(exe, sizeof exe, "%s\\test.exe", dir);
    int result = -1;
    if (copy_exe(self, exe)) {
        fflush(NULL);
        if (_putenv_s(ONE_ENV, test) == 0 && _putenv_s(STAGED_ENV, test) == 0) {
            intptr_t r = _spawnl(_P_WAIT, exe, exe, (char *)NULL);
            result = r < 0 ? -1 : (int)r;
        }
        _putenv_s(ONE_ENV, "");
        _putenv_s(STAGED_ENV, "");
    }
    if (clear_tree(dir) != 0 || !RemoveDirectoryA(dir)) {
        fprintf(stderr, "cannot remove staged test directory: %s\n", dir);
        result = -1;
    }
    return result;
}
#else
int t_run_staged_exe(const char *test)
{
    char self[PATH_MAX], dir[PATH_MAX], exe[PATH_MAX + 16];
    if (!rl_exe_self(self, sizeof self) || !t_mkdtemp(dir, sizeof dir, "relift-test-exe-XXXXXX"))
        return -1;
    int dirfd = open(dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    struct stat created;
    if (dirfd < 0 || fstat(dirfd, &created) != 0) {
        int error = errno;
        perror("opening staged test directory");
        if (dirfd >= 0)
            close(dirfd);
        (void)rmdir(dir);
        errno = error;
        return -1;
    }
    snprintf(exe, sizeof exe, "%s/test", dir);
    int result = -1;
    if (copy_exe(self, exe)) {
        fflush(NULL);
        pid_t pid = fork();
        if (pid == 0) {
            if (setenv(ONE_ENV, test, 1) == 0 && setenv(STAGED_ENV, test, 1) == 0)
                execl(exe, exe, (char *)NULL);
            _exit(126);
        }
        if (pid > 0) {
            int status;
            pid_t got;
            do {
                got = waitpid(pid, &status, 0);
            } while (got < 0 && errno == EINTR);
            if (got == pid && WIFEXITED(status))
                result = WEXITSTATUS(status);
        }
    }
    struct stat current;
    if (lstat(dir, &current) != 0 || current.st_dev != created.st_dev || current.st_ino != created.st_ino) {
        fprintf(stderr, "staged test directory changed; leaving both directories alone: %s\n", dir);
        result = -1;
    } else if (clear_staged_dir(dirfd) != 0 || lstat(dir, &current) != 0 || current.st_dev != created.st_dev ||
               current.st_ino != created.st_ino || rmdir(dir) != 0) {
        fprintf(stderr, "cannot remove staged test directory safely: %s\n", dir);
        result = -1;
    }
    close(dirfd);
    return result;
}
#endif


#if defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define RUNNER_TSAN 1
#endif
#endif
#if defined(__SANITIZE_THREAD__) && !defined(RUNNER_TSAN)
#define RUNNER_TSAN 1
#endif

/**
 * @brief Sets RELIFT_SPIRV_VAL to spirv-val when it is unset and spirv-val is on the path, so tests check every module.
 * Not in a ThreadSanitizer build: the validator runs through popen, and TSan's interceptor stops the process at the
 * posix_spawn under it (a CHECK in tsan_interceptors_posix.cpp), so a race test could not run past device bring-up.
 * RELIFT_SPIRV_VAL set by hand still turns it on.
 */
#if defined(RL_TEST_SPIRV_TOOLS)
static rl_spirv_status validate_in_process(const uint32_t *w, size_t n, const char *cmd, char *msg, size_t cap)
{
    if (strcmp(cmd, "spirv-val --target-env vulkan1.3 -"))
        return RL_SPIRV_UNCHECKED;
    spv_context ctx = spvContextCreate(SPV_ENV_VULKAN_1_3);
    if (!ctx)
        return RL_SPIRV_UNCHECKED;
    spv_diagnostic diagnostic = NULL;
    spv_result_t result = spvValidateBinary(ctx, w, n, &diagnostic);
    if (result != SPV_SUCCESS)
        snprintf(msg, cap, "%s", diagnostic && diagnostic->error ? diagnostic->error : "validation failed");
    spvDiagnosticDestroy(diagnostic);
    spvContextDestroy(ctx);
    return result == SPV_SUCCESS ? RL_SPIRV_VALID : RL_SPIRV_INVALID;
}
#endif

static void find_spirv_val(void)
{
#if defined(RL_TEST_SPIRV_TOOLS)
    rl_spirv_set_validator(validate_in_process);
    setenv(RL_SPIRV_VAL_ENV, "spirv-val --target-env vulkan1.3 -", 0);
    return;
#endif
#if defined(RUNNER_TSAN)
    return;
#endif
    const char *path = getenv("PATH");
    if (getenv(RL_SPIRV_VAL_ENV) || !path)
        return;
    while (*path) {
        size_t len = strcspn(path, ":");
        char exe[4096];
        if (len && len < sizeof exe - 16) {
            snprintf(exe, sizeof exe, "%.*s/spirv-val", (int)len, path);
            if (access(exe, X_OK) == 0) {
                setenv(RL_SPIRV_VAL_ENV, "spirv-val --target-env vulkan1.3 -", 0);
                return;
            }
        }
        path += len;
        if (*path)
            path++;
    }
}

static struct test {
    const char *name;
    t_fn *fn;
} *g_tests;
static int g_count, g_cap;
static int g_failed;
static bool g_skipped;
static bool g_device_probed;
static bool g_suite_device_probed;
static const char *g_fail_suite, *g_skip_suite;

typedef enum t_outcome {
    T_PASSED = 0,
    T_FAILED = 1,
    T_ERROR = 2,
    T_SKIPPED = 77,
} t_outcome;

void t_register(const char *name, t_fn *fn)
{
    if (g_count == g_cap) {
        int cap = g_cap ? 2 * g_cap : 256;
        struct test *t = realloc(g_tests, (size_t)cap * sizeof *t);
        if (!t) {
            fprintf(stderr, "cannot register test %s\n", name);
            exit(1);
        }
        g_tests = t;
        g_cap = cap;
    }
    g_tests[g_count].name = name;
    g_tests[g_count].fn = fn;
    g_count++;
}

void t_fail(const char *file, int line, const char *expr, unsigned long long a, unsigned long long b, int has_values)
{
    g_failed++;
    if (has_values)
        fprintf(stderr, "  %s:%d: CHECK(%s) failed: 0x%llx != 0x%llx\n", file, line, expr, a, b);
    else
        fprintf(stderr, "  %s:%d: CHECK(%s) failed\n", file, line, expr);
}

void t_skip(const char *reason)
{
    g_skipped = true;
    fprintf(stderr, "  prerequisite unavailable: %s\n", reason);
}

bool t_stopped(void) { return g_failed || g_skipped; }

bool t_ci_prerequisite(const char *name, bool present, const char *file, int line)
{
    const char *ci = getenv("RELIFT_CI");
    if (!present && name && *name && ci && !strcmp(ci, "1")) {
        t_fail(file, line, name, 0, 0, 0);
        return false;
    }
    return t_prerequisite(name, present, file, line);
}

int t_result(void) { return g_failed ? T_FAILED : g_skipped ? T_SKIPPED : T_PASSED; }

void t_note(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
}

void t_skip_suite(const char *reason) { g_skip_suite = reason; }
void t_fail_suite(const char *reason) { g_fail_suite = reason; }
void t_device_probed_suite(void) { g_suite_device_probed = true; }

bool t_need_vk(int status, const char *file, int line)
{
    if (status == 1) {
        g_device_probed = true;
        return true;
    }
    if (status != 0)
        t_fail(file, line, "host Vulkan device probe/setup failed", 0, 0, 0);
    else if (g_device_probed || g_suite_device_probed)
        t_fail(file, line, "device unavailable after successful probe", 0, 0, 0);
    else if (getenv("RELIFT_VK_REQUIRE"))
        t_fail(file, line, "required host Vulkan device unavailable", 0, 0, 0);
    else
        t_skip("no usable host Vulkan ICD or physical device");
    return false;
}

bool t_need_feature(const char *name, bool present, const char *file, int line)
{
    if ((!g_device_probed && !g_suite_device_probed) || !name || !*name) {
        t_fail(file, line, "named feature requires a successful device probe", 0, 0, 0);
        return false;
    }
    if (!present)
        t_skip(name);
    return present;
}

void t_check_child(int status, const char *name, const char *file, int line)
{
    if (status >= 0 && WIFEXITED(status) && WEXITSTATUS(status) == T_SKIPPED)
        t_skip(name);
    else if (status < 0 || !WIFEXITED(status) || WEXITSTATUS(status) != T_PASSED)
        t_fail(file, line, name, (unsigned)status, 0, 1);
}

uint8_t *t_mem(void) { return rl_mem_base(); }

t_probe t_read(uint64_t a)
{
    t_probe p = { false, 0 };
    rl_fault_catch fc;
    rl_fault_catch *prev = rl_fault_arm(&fc);
    if (RL_FAULT_SETJMP(fc.jb) == 0) {
        volatile uint8_t *m = t_mem();
        (void)m[a];
    } else {
        p.faulted = true;
        p.addr = fc.fault.guest_addr;
    }
    rl_fault_disarm(prev);
    return p;
}

t_probe t_write(uint64_t a, uint8_t v)
{
    t_probe p = { false, 0 };
    rl_fault_catch fc;
    rl_fault_catch *prev = rl_fault_arm(&fc);
    if (RL_FAULT_SETJMP(fc.jb) == 0) {
        volatile uint8_t *m = t_mem();
        m[a] = v;
        rl_dirty_mark(a, 1);
    } else {
        p.faulted = true;
        p.addr = fc.fault.guest_addr;
    }
    rl_fault_disarm(prev);
    return p;
}

/** @brief The wall clock in seconds since the epoch, as the kernel log's short-unix times. */
static double wall_s(void)
{
    struct timespec ts;
#if defined(_WIN32)
    timespec_get(&ts, TIME_UTC);
#else
    clock_gettime(CLOCK_REALTIME, &ts);
#endif
    return (double)ts.tv_sec + ts.tv_nsec / 1e9;
}

/**
 * @brief The NVIDIA driver's names for a graphics engine class and one of its methods (NVIDIA's open-gpu-doc class
 * headers, classes/3d/clc797.h for AMPERE_B), for the Xid failure line; "" when not known.
 */
static const char *xid_class_name(unsigned cls)
{
    switch (cls) {
    case 0xc797: return "AMPERE_B (Ampere 3D)";
    case 0xc7c0: return "AMPERE_COMPUTE_B";
    case 0xc997: return "ADA_A (Ada 3D)";
    case 0xc9c0: return "ADA_COMPUTE_A";
    default: return "";
    }
}

static const char *xid_method_name(unsigned cls, unsigned off)
{
    if ((cls & 0xff) != 0x97)
        return "";
    switch (off) {
    case 0x0270: return "DRAW_VERTEX_ARRAY_BEGIN_END_A (a draw launch)";
    case 0x0274: return "DRAW_VERTEX_ARRAY_BEGIN_END_B (a draw launch)";
    case 0x0278: return "DRAW_VERTEX_ELEMENTS (a draw launch)";
    case 0x1614: return "DRAW_BEGIN (a draw launch)";
    case 0x1618: return "DRAW_END";
    default: return "";
    }
}

static int xid_attribute(const char *log, const char *comm, const t_span *spans, int n, char *why, size_t why_len,
                         const char **next, bool *unmatched)
{
    *next = NULL;
    for (const char *line = log; line && *line;) {
        const char *end = strchr(line, '\n');
        size_t len = end ? (size_t)(end - line) : strlen(line);
        char buf[1024];
        if (len >= sizeof buf)
            len = sizeof buf - 1;
        memcpy(buf, line, len);
        buf[len] = 0;
        line = end ? end + 1 : NULL;
        const char *x = strstr(buf, "NVRM: Xid");
        if (!x)
            continue;
        double at = strtod(buf, NULL);
        const char *p = strstr(x, "pid=");
        long pid = p ? strtol(p + 4, NULL, 10) : -1;
        const char *nm = strstr(x, "name=");
        bool ours = false;
        if (nm && comm) {
            size_t cl = strcspn(nm + 5, ", ");
            ours = cl && !strncmp(nm + 5, comm, cl);
        }
        int hit = -1;
        for (int i = 0; i < n && hit < 0; i++)
            if (spans[i].pid > 0 && spans[i].pid == pid)
                hit = i;
        for (int i = 0; i < n && hit < 0 && ours; i++)
            if (at >= spans[i].start && at <= spans[i].end + 2.0)
                hit = i;
        if (hit < 0) {
            if (unmatched && !*unmatched) {
                *unmatched = true;
                fprintf(stderr, "unmatched NVIDIA Xid: time=%.9f pid=%ld name=%.*s comm=%s\n", at, pid,
                        nm ? (int)strcspn(nm + 5, ", ") : 0, nm ? nm + 5 : "", comm ? comm : "");
                int i = 0;
                while (i + 1 < n && spans[i + 1].start <= at)
                    i++;
                if (i < n)
                    fprintf(stderr, "  span pid=%ld start=%.9f end=%.9f\n", spans[i].pid, spans[i].start, spans[i].end);
            }
            continue;
        }
        unsigned xid = 0, cls = 0, off = 0, data = 0, code = 0;
        const char *k = strstr(x, "): ");
        if (k)
            xid = (unsigned)strtoul(k + 3, NULL, 10);
        if ((k = strstr(x, "Class ")) && (k = strstr(k + 6, "Class ")))
            cls = (unsigned)strtoul(k + 6, NULL, 16);
        if ((k = strstr(x, "Offset ")))
            off = (unsigned)strtoul(k + 7, NULL, 16);
        if ((k = strstr(x, "Data ")))
            data = (unsigned)strtoul(k + 5, NULL, 16);
        if ((k = strstr(x, "ErrorCode ")))
            code = (unsigned)strtoul(k + 10, NULL, 16);
        snprintf(why, why_len, "NVIDIA Xid %u (pid %ld): class %04x %s, method 0x%04x %s, data 0x%x, error code 0x%x", xid,
                 pid, cls, xid_class_name(cls), off, xid_method_name(cls, off), data, code);
        *next = line;
        return hit;
    }
    return -1;
}

int t_xid_attribute(const char *log, const char *comm, const t_span *spans, int n, char *why, size_t why_len,
                    const char **next)
{
    return xid_attribute(log, comm, spans, n, why, why_len, next, NULL);
}

#if defined(__linux__) && !defined(__ANDROID__)
void t_xid_environment(void)
{
    extern char **environ;
    fputs("  Xid environment:", stderr);
    for (char **v = environ; *v; v++) {
        if (!strncmp(*v, "RELIFT_TEST_", 12) || !strncmp(*v, "RELIFT_XID_", 11) || !strncmp(*v, "TMPDIR=", 7))
            fprintf(stderr, " %.*s", (int)strcspn(*v, "="), *v);
    }
    fputc('\n', stderr);
}

int t_read_pipe(FILE *f, char **text, size_t *len)
{
    size_t cap = 65536;
    *len = 0;
    *text = malloc(cap);
    if (!*text)
        return ENOMEM;
    for (;;) {
        errno = 0;
        *len += fread(*text + *len, 1, cap - *len - 1, f);
        (*text)[*len] = 0;
        if (ferror(f)) {
            if (errno != EINTR)
                return errno ? errno : EIO;
            clearerr(f);
        } else if (feof(f)) {
            return 0;
        }
        if (*len + 1 == cap) {
            if (cap > SIZE_MAX / 2)
                return EOVERFLOW;
            char *more = realloc(*text, cap *= 2);
            if (!more)
                return ENOMEM;
            *text = more;
        }
    }
}

/** @brief An explicit log source is required; the host journal is best effort. */
static int xid_incomplete(bool custom, int n, t_outcome *result, int *skipped, const char *reason)
{
    fprintf(stderr, "relift runtime tests: GPU fault check incomplete: %s %s\n",
            custom ? "RELIFT_TEST_KLOG" : "journalctl", reason);
    int errors = 0;
    if (custom) {
        for (int i = 0; i < n; i++) {
            if (result[i] == T_PASSED || result[i] == T_SKIPPED) {
                *skipped -= result[i] == T_SKIPPED;
                result[i] = T_ERROR;
                errors++;
            }
        }
    }
    return errors;
}

/**
 * @brief After a run: the kernel log since start (journalctl -k, or RELIFT_TEST_KLOG's command, which gets the start
 * time as its argument) for NVIDIA Xid errors, each laid to the test whose child it named or in whose time it fell.
 * A test that faulted the GPU fails though it passed its checks: the driver reports the fault and the test does not
 * see it. RELIFT_TEST_XID=0 turns the check off. Returns the number of new failures and errors.
 */
static int xid_check(const t_span *spans, int n, t_outcome *result, double start, int *skipped)
{
    const char *off = getenv("RELIFT_TEST_XID");
    if ((off && *off == '0') || !n)
        return 0;
    char cmd[512], reason[256] = "";
    const char *source = getenv("RELIFT_TEST_KLOG");
    bool custom = source && *source;
    int used = custom ? snprintf(cmd, sizeof cmd, "%s %.6f", source, start) :
                        snprintf(cmd, sizeof cmd, "journalctl -k -q --no-pager -o short-unix --since @%.6f 2>/dev/null", start);
    if (used < 0 || (size_t)used >= sizeof cmd)
        return xid_incomplete(custom, n, result, skipped, "command too long");
    FILE *f = popen(cmd, "r");
    if (!f) {
        snprintf(reason, sizeof reason, "could not start: %s", strerror(errno));
        return xid_incomplete(custom, n, result, skipped, reason);
    }
    char *log;
    size_t len;
    int err = t_read_pipe(f, &log, &len);
    int st = pclose(f);
    if (err)
        snprintf(reason, sizeof reason, "read failed: %s", strerror(err));
    else if (st == -1)
        snprintf(reason, sizeof reason, "wait failed: %s", strerror(errno));
    else if (WIFSIGNALED(st))
        snprintf(reason, sizeof reason, "terminated by signal %d", WTERMSIG(st));
    else if (st != 0)
        snprintf(reason, sizeof reason, "exited with status %d", WEXITSTATUS(st));
    else if (memchr(log, 0, len))
        snprintf(reason, sizeof reason, "returned a NUL byte");
    char comm[32] = "";
    FILE *c = fopen("/proc/self/comm", "r");
    if (c) {
        if (fgets(comm, sizeof comm, c))
            comm[strcspn(comm, "\n")] = 0;
        fclose(c);
    }
    if (!*reason && !*comm && log && strstr(log, "NVRM: Xid"))
        snprintf(reason, sizeof reason, "cannot match Xid names without /proc/self/comm");
    int newly = 0;
    bool unmatched = false;
    for (const char *at = log; at && *at;) {
        char why[512];
        const char *next;
        int i = xid_attribute(at, comm, spans, n, why, sizeof why, &next, &unmatched);
        if (i < 0)
            break;
        fprintf(stderr, "FAIL %s faulted the GPU: %s\n", g_tests[spans[i].test].name, why);
        newly += result[i] != T_FAILED && result[i] != T_ERROR;
        *skipped -= result[i] == T_SKIPPED;
        if (result[i] != T_ERROR)
            result[i] = T_FAILED;
        at = next;
    }
    free(log);
    if (unmatched)
        t_xid_environment();
    if (*reason)
        newly += xid_incomplete(custom, n, result, skipped, reason);
    return newly;
}
#endif

static bool selected(const char *name, int argc, char **argv)
{
    if (argc < 2)
        return true;
    for (int i = 1; i < argc; i++)
        if (strstr(name, argv[i]))
            return true;
    return false;
}

void (*t_timed_out)(void);

#if !defined(_WIN32)
static void on_alarm(int sig)
{
    static const char msg[] = "  the test ran past 60 s\n";
    (void)!write(2, msg, sizeof msg - 1);
    if (t_timed_out)
        t_timed_out();
    signal(sig, SIG_DFL);
    raise(sig);
}
#endif

static t_outcome run_body(int i)
{
    g_failed = 0;
    g_skipped = false;
    g_device_probed = false;
    if (g_fail_suite)
        t_fail(__FILE__, __LINE__, g_fail_suite, 0, 0, 0);
    else if (g_skip_suite && getenv("RELIFT_VK_REQUIRE"))
        t_fail(__FILE__, __LINE__, g_skip_suite, 0, 0, 0);
    else if (g_skip_suite)
        t_skip(g_skip_suite);
    else
        g_tests[i].fn();
    return t_result();
}

static t_outcome run_one(int i)
{
#if !defined(_WIN32)
    signal(SIGALRM, on_alarm);
    alarm(60);
#endif
    t_outcome result = run_body(i);
    fflush(stdout);
    fflush(stderr);
    return result;
}

#define RECEIPT_WORKER_ENV "RELIFT_TEST_RECEIPT_WORKER"

static int worker_exit(t_outcome outcome, bool receipt)
{
    return receipt ? (outcome == T_PASSED ? 192 : outcome == T_FAILED ? 193 : outcome == T_SKIPPED ? 194 : 195)
                   : (int)outcome;
}

static t_outcome worker_result(int code, bool receipt)
{
    if (code == worker_exit(T_PASSED, receipt))
        return T_PASSED;
    if (code == worker_exit(T_FAILED, receipt))
        return T_FAILED;
    if (code == worker_exit(T_SKIPPED, receipt))
        return T_SKIPPED;
    return T_ERROR;
}

#if defined(__APPLE__)
static pid_t spawn_one(int i, bool receipt)
{
    char self[4096];
    uint32_t size = sizeof self;
    if (_NSGetExecutablePath(self, &size) != 0)
        return -1;
    size_t n = 0;
    while (environ[n])
        n++;
    char **env = calloc(n + 4, sizeof *env);
    char one[512];
    char fixtures[sizeof FIXTURE_ENV + PATH_MAX];
    if (!env)
        return -1;
    snprintf(one, sizeof one, "%s=%s", ONE_ENV, g_tests[i].name);
    snprintf(fixtures, sizeof fixtures, "%s=%s", FIXTURE_ENV, g_fixture_dir.path);
    size_t m = 0;
    for (size_t j = 0; j < n; j++)
        if (strncmp(environ[j], ONE_ENV "=", sizeof ONE_ENV) &&
            strncmp(environ[j], FIXTURE_ENV "=", sizeof FIXTURE_ENV) &&
            strncmp(environ[j], RECEIPT_WORKER_ENV "=", sizeof RECEIPT_WORKER_ENV))
            env[m++] = environ[j];
    env[m++] = one;
    env[m++] = fixtures;
    if (receipt)
        env[m++] = RECEIPT_WORKER_ENV "=1";
    env[m] = NULL;
    char *argv[] = { self, WORKER_ARG, NULL };
    pid_t pid;
    int e = posix_spawn(&pid, self, NULL, NULL, argv, env);
    free(env);
    return e ? -1 : pid;
}
#elif defined(_WIN32)
/** @brief Starts this test in a new process of the same program, as on Apple hosts: the process handle, or -1. */
static pid_t spawn_one(int i, bool receipt)
{
    char self[PATH_MAX];
    if (!rl_exe_self(self, sizeof self))
        return -1;
    fflush(stdout);
    fflush(stderr);
    intptr_t h = -1;
    if (_putenv_s(ONE_ENV, g_tests[i].name) == 0 && _putenv_s(FIXTURE_ENV, g_fixture_dir.path) == 0 &&
        _putenv_s(RECEIPT_WORKER_ENV, receipt ? "1" : "") == 0)
        h = _spawnl(_P_NOWAIT, self, self, WORKER_ARG, (char *)NULL);
    _putenv_s(RECEIPT_WORKER_ENV, "");
    _putenv_s(ONE_ENV, "");
    _putenv_s(FIXTURE_ENV, "");
    return h == -1 ? -1 : (pid_t)h;
}

/** @brief A Windows exit code as a POSIX wait status: abort's 3 (and an unhandled exception) as SIGABRT, else the code. */
static int win_status(DWORD code)
{
    if (code == 3 || code >= 0xC0000000u)
        return 6;
    return (int)((code & 0xff) << 8);
}

/** @brief Waits for a test's process, ending it after 60 s as the alarm does elsewhere: its exit status, or -1 when it was ended or could not be waited for. */
static int wait_child(pid_t pid, bool receipt)
{
    HANDLE h = (HANDLE)(intptr_t)pid;
    DWORD w = WaitForSingleObject(h, 60000);
    if (w == WAIT_TIMEOUT) {
        fputs("  the test ran past 60 s\n", stderr);
        TerminateProcess(h, 3);
        WaitForSingleObject(h, INFINITE);
        CloseHandle(h);
        return -1;
    }
    DWORD code = 0;
    bool ok = w == WAIT_OBJECT_0 && GetExitCodeProcess(h, &code);
    CloseHandle(h);
    if (receipt && code > 255 && code < 0xC0000000u)
        return -1;
    return ok ? win_status(code) : -1;
}
#else
static pid_t spawn_one(int i, bool receipt)
{
    fflush(stdout);
    fflush(stderr);
    pid_t pid = fork();
    if (pid == 0)
        _exit(worker_exit(run_one(i), receipt));
    return pid;
}
#endif

/** @brief A test can skip when Vulkan is optional, but it must never pass on a substitute GPU. */
static void missing_adapter(const char *name)
{
    fprintf(stderr, "required Vulkan device not found: %s\n", name);
    _exit(1);
}

static bool write_results(const char *path, const t_span *spans, const t_outcome *results, int count, bool receipt)
{
    if (!count) {
        fputs("cannot record an empty runtime-test selection\n", stderr);
        return false;
    }
    FILE *out = fopen(path, receipt ? "wx" : "w");
    if (!out) {
        perror(path);
        return false;
    }
    bool good = true;
    for (int i = 0; i < count; i++) {
        t_outcome result = results[i];
        if (result == T_ERROR && receipt)
            continue;
        const char *status = result == T_PASSED ? "pass" : result == T_SKIPPED ? "skip" :
                             result == T_FAILED ? "fail" : "error";
        if (fprintf(out, "%s\t%s\n", g_tests[spans[i].test].name, status) < 0) {
            good = false;
            break;
        }
    }
    if (fclose(out) != 0)
        good = false;
    if (!good)
        fprintf(stderr, "cannot write complete runtime results to %s\n", path);
    return good;
}

static bool plan_receipts(const char *dir, int argc, char **argv, const char *only, char *result, size_t cap)
{
    const char *suite = argv[0];
    for (const char *c = suite; *c; c++)
        if (*c == '/' || *c == '\\')
            suite = c + 1;
    if (!*suite || suite[strspn(suite, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.")])
        return false;
#if defined(_WIN32)
    unsigned long pid = GetCurrentProcessId();
#else
    unsigned long pid = (unsigned long)getpid();
#endif
    char root[PATH_MAX];
#if defined(_WIN32)
    DWORD length = GetFullPathNameA(dir, sizeof root, root, NULL);
    if (!length || length >= sizeof root)
        return false;
#else
    if (!realpath(dir, root)) {
        perror(dir);
        return false;
    }
#endif
    char plan[PATH_MAX];
    FILE *out = NULL;
    for (unsigned n = 0; n < 1024; n++) {
        int size = snprintf(plan, sizeof plan, "%s/%s.%lu-%u.plan", root, suite, pid, n);
        if (size < 0 || (size_t)size >= sizeof plan)
            return false;
        size = snprintf(result, cap, "%s/%s.%lu-%u.result", root, suite, pid, n);
        if (size < 0 || (size_t)size >= cap)
            return false;
        out = fopen(plan, "wx");
        if (out)
            break;
        if (errno != EEXIST) {
            perror(plan);
            return false;
        }
    }
    if (!out)
        return false;
    bool ok = true;
    for (int i = 0; i < g_count; i++) {
        const char *name = g_tests[i].name;
        if ((only ? !strcmp(name, only) : selected(name, argc, argv)) && fprintf(out, "%s\n", name) < 0) {
            ok = false;
            break;
        }
    }
    return fclose(out) == 0 && ok;
}

#define CHILD_ENV "RELIFT_TEST_CHILD"
#define CHILD_ARG_ENV "RELIFT_TEST_CHILD_ARG"

#if defined(_WIN32)
int t_child(t_child_fn *fn, const char *arg, char *err, size_t cap)
{
    char self[PATH_MAX], off[32], errpath[PATH_MAX];
    if (!rl_exe_self(self, sizeof self))
        return -1;
    snprintf(off, sizeof off, "%lld", (long long)((intptr_t)fn - (intptr_t)&t_child));
    int saved = -1, tmp = -1;
    fflush(NULL);
    if (err) {
        tmp = t_mkstemp(errpath, sizeof errpath, "relift-child-err-XXXXXX");
        if (tmp < 0)
            return -1;
        saved = _dup(2);
        _dup2(tmp, 2);
    }
    _putenv_s(CHILD_ENV, off);
    _putenv_s(CHILD_ARG_ENV, arg ? arg : "");
    intptr_t h = _spawnl(_P_NOWAIT, self, self, WORKER_ARG, (char *)NULL);
    _putenv_s(CHILD_ENV, "");
    _putenv_s(CHILD_ARG_ENV, "");
    if (err) {
        _dup2(saved, 2);
        _close(saved);
    }
    int status = -1;
    if (h != -1) {
        WaitForSingleObject((HANDLE)h, INFINITE);
        DWORD code = 0;
        if (GetExitCodeProcess((HANDLE)h, &code))
            status = win_status(code);
        CloseHandle((HANDLE)h);
    }
    if (err) {
        _lseek(tmp, 0, SEEK_SET);
        int n = _read(tmp, err, cap ? (unsigned)cap - 1 : 0);
        int k = 0;
        for (int i = 0; i < n; i++)
            if (err[i] != '\r' || i + 1 >= n || err[i + 1] != '\n')
                err[k++] = err[i];
        err[k] = 0;
        _close(tmp);
        DeleteFileA(errpath);
    }
    return status;
}

/** @brief In a process t_child started: runs its body and exits with its code; returns when this is no such process. */
static void child_main(void)
{
    const char *off = getenv(CHILD_ENV);
    if (!off || !*off)
        return;
    t_child_fn *fn = (t_child_fn *)((intptr_t)&t_child + (intptr_t)strtoll(off, NULL, 10));
    const char *arg = getenv(CHILD_ARG_ENV);
    static char copy[32768];
    snprintf(copy, sizeof copy, "%s", arg ? arg : "");
    _putenv_s(CHILD_ENV, "");
    _putenv_s(CHILD_ARG_ENV, "");
    int code = fn(copy);
    fflush(NULL);
    _exit(code);
}
#else
int t_child(t_child_fn *fn, const char *arg, char *err, size_t cap)
{
    int fds[2] = { -1, -1 };
    if (err && pipe(fds) != 0)
        return -1;
    fflush(NULL);
    pid_t pid = fork();
    if (pid < 0) {
        if (err) {
            close(fds[0]);
            close(fds[1]);
        }
        return -1;
    }
    if (pid == 0) {
        if (err) {
            close(fds[0]);
            dup2(fds[1], 2);
            close(fds[1]);
        }
        int code = fn(arg ? arg : "");
        fflush(NULL);
        _exit(code);
    }
    if (err) {
        close(fds[1]);
        size_t n = 0;
        for (ssize_t r; cap && n < cap - 1 && (r = read(fds[0], err + n, cap - 1 - n)) != 0;)
            if (r > 0)
                n += (size_t)r;
            else if (errno != EINTR)
                break;
        err[cap ? n : 0] = 0;
        char drain[256];
        while (read(fds[0], drain, sizeof drain) > 0)
            ;
        close(fds[0]);
    }
    int status;
    pid_t got;
    do {
        got = waitpid(pid, &status, 0);
    } while (got < 0 && errno == EINTR);
    return got == pid ? status : -1;
}
#endif

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "--list-cases")) {
        int found = 0;
        for (int i = 0; i < g_count; i++) {
            if (!selected(g_tests[i].name, argc - 1, argv + 1))
                continue;
            if (puts(g_tests[i].name) == EOF)
                return 1;
            found++;
        }
        return !found || fflush(stdout) == EOF;
    }
#if defined(_WIN32)
    child_main();
#endif
    const char *only = getenv(ONE_ENV);
    bool worker = getenv(STAGED_ENV) != NULL;
    bool receipt_worker = false;
#if defined(__APPLE__) || defined(_WIN32)
    bool spawned = argc == 2 && !strcmp(argv[1], WORKER_ARG);
    worker = worker || spawned;
    receipt_worker = spawned && getenv(RECEIPT_WORKER_ENV) != NULL;
#endif
    char receipt[PATH_MAX] = {0};
    const char *receipt_dir = getenv("RELIFT_TEST_RECEIPTS_DIR");
    if (receipt_dir && *receipt_dir && !worker) {
        if (!plan_receipts(receipt_dir, argc, argv, only && *only ? only : NULL, receipt, sizeof receipt)) {
            fputs("relift runtime tests: cannot write receipt plan\n", stderr);
            return 1;
        }
        unsetenv("RELIFT_TEST_RECEIPTS_DIR");
        only = getenv(ONE_ENV);
    }
    if (!init_fixture_root()) {
        fprintf(stderr, "relift runtime tests: cannot create a private fixture root in the test temporary directory\n");
        return 1;
    }
#if defined(__linux__) && !defined(__ANDROID__)
    if (!isolate_test_data()) {
        fprintf(stderr, "relift runtime tests: cannot create a private XDG_DATA_HOME in the test temporary directory\n");
        return 1;
    }
#endif
    int run = 0, failed = 0, skipped = 0;
    bool nofork = getenv("RELIFT_TEST_NOFORK") != NULL;
    find_spirv_val();
    rl_config_load();
    const char *device = getenv("RELIFT_VK_DEVICE");
    if (device && *device)
        rl_vkdev_on_miss(missing_adapter);
    if (only && *only) {
        for (int i = 0; i < g_count; i++) {
            if (strcmp(g_tests[i].name, only))
                continue;
            t_outcome result = run_one(i);
            if (*receipt && !write_results(receipt, &(t_span){ .test = i }, &result, 1, true))
                return 1;
            if (!worker) {
                fprintf(stderr, "1 tests, %d failed (" ONE_ENV "=%s)", result == T_FAILED, only);
                if (result == T_SKIPPED)
                    fputs(", 1 skipped", stderr);
                fputc('\n', stderr);
            }
            return worker_exit(result, receipt_worker);
        }
        fprintf(stderr, "relift runtime tests: no test %s\n", only);
        if (!worker)
            fprintf(stderr, "0 tests, 0 failed (" ONE_ENV "=%s)\n", only);
        return 1;
    }
    fprintf(stderr, "relift runtime tests: host page %u\n", rl_os_page_size());
    t_span *spans = calloc((size_t)g_count + 1, sizeof *spans);
    t_outcome *results = calloc((size_t)g_count + 1, sizeof *results);
    const char *result_env = getenv("RELIFT_TEST_RESULT_FILE");
    char *result_path = result_env ? strdup(result_env) : NULL;
    if (!spans || !results || (result_env && !result_path)) {
        fputs("relift runtime tests: cannot allocate test results\n", stderr);
        free(spans);
        free(results);
        free(result_path);
        return 1;
    }
    unsetenv("RELIFT_TEST_RESULT_FILE");
    double start = wall_s();
    for (int i = 0; i < g_count; i++) {
        if (!selected(g_tests[i].name, argc, argv))
            continue;
        spans[run].test = i;
        spans[run].start = wall_s();
        run++;
        uint64_t t0 = rl_clock_ns();
        t_outcome result = T_ERROR;
        if (nofork) {
            result = run_body(i);
        } else {
            pid_t pid = spawn_one(i, *receipt != 0);
            spans[run - 1].pid = pid;
            int st = 0;
            if (pid < 0)
                fprintf(stderr, "  cannot start the test's child\n");
            else {
#if defined(_WIN32)
                st = wait_child(pid, *receipt != 0);
                pid_t got = st < 0 ? -1 : pid;
#else
                pid_t got;
                do {
                    got = waitpid(pid, &st, 0);
                } while (got < 0 && errno == EINTR);
#endif
                if (got != pid)
                    perror("waiting for the test's child");
                else if (WIFEXITED(st))
                    result = worker_result(WEXITSTATUS(st), *receipt != 0);
                else if (WIFSIGNALED(st))
                    fprintf(stderr, "  killed by signal %d\n", WTERMSIG(st));
            }
        }
        fprintf(stderr, "%s %s (%llu ms)\n", result == T_PASSED ? "ok  " : result == T_SKIPPED ? "SKIP" : "FAIL",
                g_tests[i].name,
                (unsigned long long)((rl_clock_ns() - t0) / 1000000));
        failed += result == T_FAILED || result == T_ERROR;
        skipped += result == T_SKIPPED;
        spans[run - 1].end = wall_s();
        results[run - 1] = result;
    }
#if defined(__linux__) && !defined(__ANDROID__)
    if (!nofork)
        failed += xid_check(spans, run, results, start, &skipped);
#endif
    (void)start;
    bool recorded = !result_path || write_results(result_path, spans, results, run, false);
    if (*receipt && !write_results(receipt, spans, results, run, true))
        recorded = false;
    free(result_path);
    free(spans);
    free(results);
    if (argc > 1 && !run)
        fputs("relift runtime tests: no tests match the filters\n", stderr);
    fprintf(stderr, "%d tests, %d failed", run, failed);
    if (skipped)
        fprintf(stderr, ", %d skipped", skipped);
    if (argc > 1) {
        fputs(" (filters:", stderr);
        for (int i = 1; i < argc; i++)
            fprintf(stderr, " %s", argv[i]);
        fputc(')', stderr);
    }
    fputc('\n', stderr);
    if (run > 0 && skipped == run) {
        fprintf(stderr, "ALL TESTS SKIPPED\n");
        if (getenv("RELIFT_VK_REQUIRE"))
            return 1;
    }
    return failed || !recorded || (argc > 1 && !run) ? 1 : 0;
}

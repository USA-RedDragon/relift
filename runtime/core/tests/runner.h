/**
 * @file runner.h
 * @brief A tiny test runner shared by every runtime layer: TEST(name)
 * registers a test; each test runs in its own forked process with a fresh
 * runtime and an alarm.
 */
#ifndef RELIFT_RUNNER_H
#define RELIFT_RUNNER_H

#include "core.h"

#include <limits.h>
#include <stdio.h>
#include <string.h>

#if defined(_WIN32)
#include <direct.h>
#include <fcntl.h>
#include <io.h>
#include <stdlib.h>
/** @brief POSIX mkdir on Windows, which has no modes. */
#define mkdir(path, mode) _mkdir(path)
/** @brief POSIX pipe on Windows: a binary C runtime pipe. */
#define pipe(fds) _pipe((fds), 65536, _O_BINARY)
/** @brief The POSIX wait status macros, for the statuses t_child gives on Windows. */
#define WIFEXITED(s) (((s) & 0x7f) == 0)
#define WEXITSTATUS(s) (((s) >> 8) & 0xff)
#define WIFSIGNALED(s) (((s) & 0x7f) != 0 && ((s) & 0x7f) != 0x7f)
#define WTERMSIG(s) ((s) & 0x7f)
/** @brief Windows has no empty environment variable: setting one to "" removes it, so a test of an empty value tests an unset one there. */
#define T_EMPTY_ENV_UNSETS 1
/** @brief POSIX setenv on Windows, for tests (the C runtime's _putenv_s). */
static inline int t_win_setenv(const char *name, const char *value, int overwrite)
{
    if (!overwrite && getenv(name))
        return 0;
    return _putenv_s(name, value) == 0 ? 0 : -1;
}
/** @brief POSIX unsetenv on Windows: an empty value removes the variable. */
static inline int t_win_unsetenv(const char *name) { return _putenv_s(name, "") == 0 ? 0 : -1; }
#define setenv t_win_setenv
#define unsetenv t_win_unsetenv
#else
#define T_EMPTY_ENV_UNSETS 0
#endif

/** @brief Absolute parent for test scratch files (TMPDIR, or the POSIX default). */
const char *t_tmpdir(void);
/** @brief Creates a private fixture directory; tmpl is a basename ending in XXXXXX. */
bool t_mkdtemp(char *path, size_t size, const char *tmpl);
bool t_fixture_mkdtemp(char *path, size_t size, const char *tmpl);
/** @brief Removes a directory and everything under it; 0 on success. */
int t_remove_tree(const char *path);
/** @brief Creates a private fixture file; tmpl is a basename ending in XXXXXX. */
int t_mkstemp(char *path, size_t size, const char *tmpl);

/** @brief A private temporary directory removed when its owning scope returns. */
typedef struct t_scoped_dir {
    char path[PATH_MAX];
    int fd;
} t_scoped_dir;
bool t_scoped_dir_make(t_scoped_dir *dir, const char *tmpl);
void t_scoped_dir_cleanup(t_scoped_dir *dir);
#define T_SCOPED_DIR(name) t_scoped_dir name __attribute__((cleanup(t_scoped_dir_cleanup))) = { .fd = -1 }

/** @brief A test body. */
typedef void t_fn(void);

/** @brief The body of a test's child process: arg is the string t_child passed; the return is the child's exit code. */
typedef int t_child_fn(const char *arg);
/**
 * @brief Runs fn(arg) in a child process and waits for it: a POSIX wait status (WIFEXITED, WEXITSTATUS,
 * WIFSIGNALED, WTERMSIG), or -1 when no child could start. A fork on POSIX hosts; on Windows a new process of the
 * same test program that runs only fn (an abort there reads as SIGABRT). When err is not NULL, what the child writes
 * to stderr is kept in err (cap bytes, NUL-ended) instead of shown.
 */
int t_child(t_child_fn *fn, const char *arg, char *err, size_t cap);

/** @brief Registers a test (called from constructors). */
void t_register(const char *name, t_fn *fn);
/**
 * @brief Called in a test's process when the test runs past its time, before the process dies: a test library sets
 * it from a constructor to print what it knows of the hang (the guest threads and what they wait on). NULL when none
 * does.
 */
extern void (*t_timed_out)(void);
/** @brief Records a failure in the running test. */
void t_fail(const char *file, int line, const char *expr, unsigned long long a, unsigned long long b, int has_values);
void t_skip(const char *reason);
bool t_need_vk(int status, const char *file, int line);
bool t_need_feature(const char *name, bool present, const char *file, int line);
bool t_stopped(void);
void t_check_child(int status, const char *name, const char *file, int line);
int t_result(void);
void t_note(const char *fmt, ...) RL_PRINTF(1, 2);
void t_skip_suite(const char *reason);
void t_fail_suite(const char *reason);
void t_device_probed_suite(void);

#define T_NEED_VK(status) t_need_vk((status), __FILE__, __LINE__)
#define T_NEED_FEATURE(name, present) t_need_feature((name), (present), __FILE__, __LINE__)
#define T_CHECK_CHILD(status, name) t_check_child((status), (name), __FILE__, __LINE__)
#define T_NEED_NVN(probes) T_NEED_VK(nvn_vk_probe_status(probes))
#define T_NEED_NVN_READY() (T_NEED_NVN(&(nvn_probes){ 0 }) && T_CHECK_SETUP(nvn_vk_ready()))

static inline bool t_check_setup(bool ready, const char *file, int line, const char *expr)
{
    if (!ready)
        t_fail(file, line, expr, 0, 0, 0);
    return ready;
}

static inline bool t_fixture(bool ready, const char *file, int line, const char *expr)
{
    if (!ready && !t_stopped())
        t_fail(file, line, expr, 0, 0, 0);
    return ready;
}

#define T_CHECK_SETUP(expr) t_check_setup((expr), __FILE__, __LINE__, #expr)
#define T_FIXTURE(expr) t_fixture((expr), __FILE__, __LINE__, #expr)

static inline bool t_prerequisite(const char *name, bool present, const char *file, int line)
{
    if (!name || !*name) {
        t_fail(file, line, "prerequisite must be named", 0, 0, 0);
        return false;
    }
    if (!present)
        t_skip(name);
    return present;
}

#define T_PREREQUISITE(name, present) t_prerequisite((name), (present), __FILE__, __LINE__)
bool t_ci_prerequisite(const char *name, bool present, const char *file, int line);
#define T_CI_PREREQUISITE(name, present) t_ci_prerequisite((name), (present), __FILE__, __LINE__)

/** @brief Defines and registers a test. */
#define TEST(name)                                                              \
    static void name(void);                                                     \
    __attribute__((constructor)) static void name##_register(void)              \
    {                                                                           \
        t_register(#name, name);                                                \
    }                                                                           \
    static void name(void)

/** @brief Fails the test and returns when cond is false. */
#define CHECK(cond)                                                             \
    do {                                                                        \
        if (!(cond)) {                                                          \
            t_fail(__FILE__, __LINE__, #cond, 0, 0, 0);                         \
            return;                                                             \
        }                                                                       \
    } while (0)

/** @brief Fails the test and returns when a != b, printing both. */
#define CHECK_EQ(a, b)                                                          \
    do {                                                                        \
        unsigned long long t_a_ = (unsigned long long)(a);                      \
        unsigned long long t_b_ = (unsigned long long)(b);                      \
        if (t_a_ != t_b_) {                                                     \
            t_fail(__FILE__, __LINE__, #a " == " #b, t_a_, t_b_, 1);            \
            return;                                                             \
        }                                                                       \
    } while (0)

/** @brief True in a copy of this suite staged by t_run_staged_exe. */
bool t_staged_exe(const char *test);
/** @brief Runs one test in a temporary copy of the suite, for fixtures beside its executable. */
int t_run_staged_exe(const char *test);

#define T_WRITABLE_EXE_DIR()                                                     \
    do {                                                                        \
        if (!t_staged_exe(__func__)) {                                          \
            CHECK_EQ(t_run_staged_exe(__func__), 0);                             \
            return;                                                            \
        }                                                                       \
    } while (0)

#if defined(__linux__) && !defined(__ANDROID__)
/** @brief Read through EOF, returning zero or an errno. The caller frees even a partial buffer on failure. */
int t_read_pipe(FILE *f, char **text, size_t *len);
/** @brief Name the test environment keys relevant to an Xid mismatch without printing their values. */
void t_xid_environment(void);
#endif

/** @brief One test's run, for laying a GPU fault in the kernel log to it: its index, child and wall times (s). */
typedef struct t_span {
    int test;
    long pid;
    double start, end;
} t_span;

/**
 * @brief The first NVIDIA Xid line of kernel log text log (journalctl -o short-unix) that names one of the n runs'
 * children, or, from a process named comm, falls in a run's time (to 2 s after it ends): that run's index, with why
 * the decoded line (Xid, class and method names from NVIDIA's class headers, data, error code) and next the text after
 * the line; -1 when none.
 */
int t_xid_attribute(const char *log, const char *comm, const t_span *spans, int n, char *why, size_t why_len,
                    const char **next);

/** @brief Guest memory base of the running test (rl_mem_base). */
uint8_t *t_mem(void);

/** @brief Result of an access probe. */
typedef struct t_probe {
    /** @brief True when the access faulted. */
    bool faulted;
    /** @brief Guest fault address when faulted. */
    uint64_t addr;
} t_probe;

/** @brief Reads one byte at guest address a, catching a fault. */
t_probe t_read(uint64_t a);
/** @brief Writes one byte at guest address a, catching a fault, and sets its write mark as a lifted store does. */
t_probe t_write(uint64_t a, uint8_t v);

#endif

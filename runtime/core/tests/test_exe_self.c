/**
 * @file test_exe_self.c
 * @brief rl_exe_self: a program whose executable file was deleted while it runs (an update in place) can still run
 * itself again through it. A copy of this test program runs a test that deletes the copy, then execs rl_exe_self's
 * path; rl_exe_path names "<path> (deleted)" there, and an exec of that fails.
 */
#include "runner.h"

#include "core.h"

#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#if !defined(_WIN32)
#include <sys/wait.h>
#endif

#if defined(__linux__) || defined(__ANDROID__)

/** @brief The exit status the innermost run reports when it ran: the exec of the deleted program worked. */
#define RAN 42

static bool copy_file(const char *from, const char *to)
{
    int in = open(from, O_RDONLY), out = open(to, O_WRONLY | O_CREAT | O_TRUNC, 0755);
    bool ok = in >= 0 && out >= 0;
    char buf[1 << 16];
    for (ssize_t r; ok && (r = read(in, buf, sizeof buf)) > 0;)
        ok = write(out, buf, (size_t)r) == r;
    if (in >= 0)
        close(in);
    if (out >= 0 && close(out) != 0)
        ok = false;
    return ok;
}

/** @brief Runs exe with RELIFT_TEST_ONE=test and the extra variable set; its exit status, or -1. */
static int run(const char *exe, const char *test, const char *var)
{
    fflush(stdout);
    fflush(stderr);
    pid_t pid = fork();
    if (pid < 0)
        return -1;
    if (pid == 0) {
        setenv("RELIFT_TEST_ONE", test, 1);
        setenv(var, "1", 1);
        char *argv[] = { (char *)exe, NULL };
        execv(exe, argv);
        _exit(126);
    }
    int st = 0;
    if (waitpid(pid, &st, 0) != pid || !WIFEXITED(st))
        return -1;
    return WEXITSTATUS(st);
}

/** @brief The innermost run: exits RAN when the deleted program was run. Outside that chain a test that passes. */
TEST(exe_self_innermost_child)
{
    if (getenv("RL_EXE_SELF_INNER"))
        _exit(RAN);
}

/** @brief Run from the copy: deletes the copy, then runs itself again through rl_exe_self. */
TEST(exe_self_deleted_child)
{
    if (!getenv("RL_EXE_SELF_COPY"))
        return;
    char me[PATH_MAX];
    CHECK(rl_exe_path(me, sizeof me));
    CHECK(unlink(me) == 0);
    char self[PATH_MAX];
    CHECK(rl_exe_self(self, sizeof self));
    int st = run(self, "exe_self_innermost_child", "RL_EXE_SELF_INNER");
    if (st != RAN)
        fprintf(stderr, "  running %s after its file was deleted: exit %d (126: the exec failed)\n", self, st);
    CHECK_EQ(st, RAN);
}

TEST(exe_self_runs_the_program_after_its_file_was_deleted)
{
    char from[PATH_MAX], dir[PATH_MAX], copy[PATH_MAX + 16];
    CHECK(rl_exe_self(from, sizeof from));
    const char *base = getenv("TMPDIR");
    snprintf(dir, sizeof dir, "%s/relift-exe-XXXXXX", base && *base ? base : "/tmp");
    CHECK(mkdtemp(dir) != NULL);
    snprintf(copy, sizeof copy, "%s/tests", dir);
    CHECK(copy_file(from, copy));
    CHECK_EQ(run(copy, "exe_self_deleted_child", "RL_EXE_SELF_COPY"), 0);
    unlink(copy);
    rmdir(dir);
}

#endif

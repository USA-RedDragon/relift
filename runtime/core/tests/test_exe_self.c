/**
 * @file test_exe_self.c
 * @brief rl_exe_self: a program whose executable file was deleted while it runs (an update in place) can still run
 * itself again through it. A copy of this test program runs a test that deletes the copy, then execs rl_exe_self's
 * path; rl_exe_path names "<path> (deleted)" there, and an exec of that fails.
 */
#include "runner.h"

#include "core.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#if !defined(_WIN32)
#include <sys/stat.h>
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

TEST(exe_asset_from_launch_dir_child)
{
    if (!getenv("RL_EXE_ASSET_LINK_CHILD"))
        return;
    CHECK_EQ(chdir("/"), 0);
    size_t n = 0;
    char *data = rl_asset_load("relift-symlink-test.asset", &n);
    CHECK_EQ(n, 4);
    CHECK(data && n == 4 && memcmp(data, "link", 4) == 0);
    free(data);
}

TEST(exe_asset_resolves_relative_launch_link_after_chdir)
{
    char exe[PATH_MAX], dir[PATH_MAX], cwd[PATH_MAX];
    if (!T_CHECK_SETUP(rl_exe_path(exe, sizeof exe) && getcwd(cwd, sizeof cwd) &&
                       t_mkdtemp(dir, sizeof dir, "relift-link-XXXXXX")))
        return;
    if (!T_CHECK_SETUP(chdir(dir) == 0)) {
        rmdir(dir);
        return;
    }
    FILE *f = fopen("relift-symlink-test.asset", "wb");
    if (T_CHECK_SETUP(f != NULL)) {
        CHECK_EQ(fwrite("link", 1, 4, f), 4);
        CHECK_EQ(fclose(f), 0);
        if (T_CHECK_SETUP(symlink(exe, "tests-link") == 0)) {
            CHECK_EQ(run("./tests-link", "exe_asset_from_launch_dir_child", "RL_EXE_ASSET_LINK_CHILD"), 0);
            unlink("tests-link");
        }
        unlink("relift-symlink-test.asset");
    }
    CHECK_EQ(chdir(cwd), 0);
    CHECK_EQ(rmdir(dir), 0);
}

TEST(exe_asset_link_child)
{
    const char *root = getenv("RL_TEST_ASSET_LINK_ROOT");
    if (!root)
        return;
    if (chdir(root) != 0)
        _exit(125);
    size_t size = 0;
    void *asset = rl_asset_load("link-fixture.bin", &size);
    bool match = asset && size == 4 && memcmp(asset, "link", 4) == 0;
    free(asset);
    _exit(match ? RAN : 1);
}

static int asset_from_link(const char *root, const char *link, bool relative)
{
    fflush(stdout);
    fflush(stderr);
    pid_t pid = fork();
    if (pid < 0)
        return -1;
    if (pid == 0) {
        if (chdir(root) != 0 || setenv("RELIFT_TEST_ONE", "exe_asset_link_child", 1) != 0 ||
            setenv("RL_TEST_ASSET_LINK_ROOT", root, 1) != 0)
            _exit(125);
        const char *exe = relative ? "./launcher/run" : link;
        char *argv[] = { (char *)exe, NULL };
        execv(exe, argv);
        _exit(126);
    }
    int status;
    if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status))
        return -1;
    return WEXITSTATUS(status);
}

TEST(exe_asset_lookup_preserves_absolute_and_relative_symlink_launch_dirs)
{
    T_SCOPED_DIR(root);
    CHECK(t_scoped_dir_make(&root, "relift-link-XXXXXX"));
    char exe[PATH_MAX], link[PATH_MAX + 32];
    CHECK(rl_exe_path(exe, sizeof exe));
    CHECK_EQ(mkdirat(root.fd, "launcher", 0700), 0);
    snprintf(link, sizeof link, "%s/launcher/run", root.path);
    CHECK_EQ(symlink(exe, link), 0);
    int fd = openat(root.fd, "launcher/link-fixture.bin", O_WRONLY | O_CREAT | O_EXCL, 0600);
    CHECK(fd >= 0);
    ssize_t wrote = write(fd, "link", 4);
    CHECK_EQ(close(fd), 0);
    CHECK_EQ(wrote, 4);
    CHECK_EQ(asset_from_link(root.path, link, false), RAN);
    CHECK_EQ(asset_from_link(root.path, link, true), RAN);
}

TEST(scoped_dir_cleanup_removes_many_files_a_subdirectory_and_symlinks)
{
    T_SCOPED_DIR(root);
    CHECK(t_scoped_dir_make(&root, "relift-clean-XXXXXX"));
    char name[32];
    for (int i = 0; i < 400; i++) {
        snprintf(name, sizeof name, "file-%03d", i);
        int fd = openat(root.fd, name, O_WRONLY | O_CREAT | O_EXCL, 0600);
        CHECK(fd >= 0);
        CHECK_EQ(close(fd), 0);
    }
    CHECK_EQ(mkdirat(root.fd, "dir", 0700), 0);
    CHECK_EQ(mkdirat(root.fd, "dir/inner", 0700), 0);
    for (int i = 0; i < 100; i++) {
        snprintf(name, sizeof name, "dir/file-%03d", i);
        int fd = openat(root.fd, name, O_WRONLY | O_CREAT | O_EXCL, 0600);
        CHECK(fd >= 0);
        CHECK_EQ(close(fd), 0);
    }
    CHECK_EQ(symlinkat("file-000", root.fd, "link"), 0);
    CHECK_EQ(symlinkat("nofile", root.fd, "dangling"), 0);
    CHECK_EQ(symlinkat("dir", root.fd, "dirlink"), 0);
    char path[PATH_MAX];
    snprintf(path, sizeof path, "%s", root.path);
    t_scoped_dir_cleanup(&root);
    struct stat st;
    CHECK(lstat(path, &st) != 0 && errno == ENOENT);
}

#endif

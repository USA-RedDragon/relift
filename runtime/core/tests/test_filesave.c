/**
 * @file test_filesave.c
 * @brief Whole-file replacement by two processes on one path at once: every
 * save of both succeeds, and the file always holds one writer's whole file.
 */
#include "runner.h"

#include "core.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !defined(_WIN32)
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

TEST(an_unchanged_save_keeps_the_inode_but_changed_bytes_replace_it)
{
    char dir[PATH_MAX];
    CHECK(t_mkdtemp(dir, sizeof dir, "filesave_unchanged_XXXXXX"));
    char path[PATH_MAX + 32];
    snprintf(path, sizeof path, "%s/device.json", dir);
    static const char *const contents[] = { "{}\n", "{}\n", "[]\n", "[]\n\n" };
    ino_t prev = 0;
    for (size_t i = 0; i < sizeof contents / sizeof *contents; ++i) {
        rl_file_save save;
        FILE *f = rl_file_save_begin(&save, path, NULL);
        CHECK(f != NULL);
        CHECK(fputs(contents[i], f) >= 0);
        CHECK_EQ(rl_file_save_end_if_changed(&save, true),
                 i == 1 ? RL_FILE_SAVE_UNCHANGED : RL_FILE_SAVE_COMMITTED);
        struct stat st;
        CHECK_EQ(stat(path, &st), 0);
        CHECK_EQ(st.st_size, strlen(contents[i]));
        if (i != 0)
            CHECK_EQ(st.st_ino == prev, i == 1);
        prev = st.st_ino;
        f = fopen(path, "rb");
        CHECK(f != NULL);
        char got[8] = {0};
        CHECK_EQ(fread(got, 1, sizeof got - 1, f), strlen(contents[i]));
        CHECK_EQ(fclose(f), 0);
        CHECK(!strcmp(got, contents[i]));
    }
    CHECK_EQ(remove(path), 0);
    CHECK_EQ(rmdir(dir), 0);
}

enum { SAVE_SIZE = 256 * 1024, SAVES = 200 };

/** @brief Saves SAVES files of SAVE_SIZE bytes of fill to path; the count of saves that failed. */
static int save_many(const char *path, int fill)
{
    static unsigned char buf[SAVE_SIZE];
    memset(buf, fill, sizeof buf);
    int failed = 0;
    for (int i = 0; i < SAVES; i++) {
        rl_file_save save;
        FILE *f = rl_file_save_begin(&save, path, NULL);
        bool ok = f && fwrite(buf, 1, sizeof buf, f) == sizeof buf;
        if (!rl_file_save_complete(rl_file_save_end(&save, ok)))
            failed++;
    }
    return failed;
}

/** @brief True when path holds SAVE_SIZE bytes that are all 'a' or all 'b'. */
static bool whole(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return false;
    static unsigned char buf[SAVE_SIZE + 1];
    size_t n = fread(buf, 1, sizeof buf, f);
    fclose(f);
    if (n != SAVE_SIZE || (buf[0] != 'a' && buf[0] != 'b'))
        return false;
    for (size_t i = 1; i < n; i++)
        if (buf[i] != buf[0])
            return false;
    return true;
}

TEST(two_processes_replacing_one_file_both_succeed_and_never_tear_it)
{
    char dir[PATH_MAX];
    CHECK(t_mkdtemp(dir, sizeof dir, "filesave_test_XXXXXX"));
    char path[PATH_MAX + 32];
    snprintf(path, sizeof path, "%s/cache.bin", dir);
    pid_t kids[2];
    for (int k = 0; k < 2; k++) {
        kids[k] = fork();
        if (kids[k] == 0)
            _exit(save_many(path, k ? 'b' : 'a') ? 1 : 0);
    }
    int torn = 0;
    for (int i = 0; i < 400; i++)
        if (access(path, F_OK) == 0 && !whole(path))
            torn++;
    for (int k = 0; k < 2; k++) {
        int st = 0;
        CHECK_EQ(waitpid(kids[k], &st, 0), kids[k]);
        CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
    }
    CHECK_EQ(torn, 0);
    CHECK(whole(path));
    remove(path);
    CHECK_EQ(rmdir(dir), 0);
}

TEST(a_failed_save_leaves_the_old_file_and_no_temporary)
{
    char dir[PATH_MAX];
    CHECK(t_mkdtemp(dir, sizeof dir, "filesave_fail_XXXXXX"));
    char path[PATH_MAX + 32];
    snprintf(path, sizeof path, "%s/f.bin", dir);
    rl_file_save save;
    FILE *f = rl_file_save_begin(&save, path, NULL);
    CHECK(f != NULL);
    fputs("old", f);
    CHECK_EQ(rl_file_save_end(&save, true), RL_FILE_SAVE_COMMITTED);
    f = rl_file_save_begin(&save, path, NULL);
    CHECK(f != NULL);
    fputs("new, half written", f);
    CHECK_EQ(rl_file_save_end(&save, false), RL_FILE_SAVE_FAILED);
    char got[8] = { 0 };
    f = fopen(path, "rb");
    CHECK(f != NULL);
    if (f) {
        CHECK_EQ(fread(got, 1, sizeof got, f), 3u);
        fclose(f);
    }
    CHECK(!strcmp(got, "old"));
    remove(path);
    CHECK_EQ(rmdir(dir), 0);
}
#endif

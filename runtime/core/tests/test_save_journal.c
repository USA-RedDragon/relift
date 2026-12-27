#include "runner.h"
#include "save_journal.h"

#include <errno.h>
#if !defined(_WIN32)
#include <sys/stat.h>
#include <sys/wait.h>
#endif
#include <unistd.h>

/** @brief Another process opening the save at dir while the test holds it journaled: 0 when every open is refused as it should be. */
static int other_process(const char *dir)
{
    rl_save_mount *m = NULL;
    int e = rl_save_open(dir, RL_SAVE_JOURNALED, &m);
    if (!e) {
        rl_save_close(m);
        return 3;
    }
    if (e != EBUSY || rl_save_open(dir, RL_SAVE_DIRECT, &m) != EBUSY)
        return 4;
    if (rl_save_open(dir, RL_SAVE_READONLY, &m))
        return 5;
    rl_save_close(m);
    return 0;
}

static bool save_byte(const char *path, int value)
{
    FILE *file = fopen(path, "wb");
    if (!file)
        return false;
    bool written = fputc(value, file) == value;
    return fclose(file) == 0 && written;
}

static int load_byte(const char *path)
{
    FILE *file = fopen(path, "rb");
    if (!file)
        return EOF;
    int value = fgetc(file);
    fclose(file);
    return value;
}

#if !defined(_WIN32)
TEST(save_journal_follows_user_parent_but_not_the_save_leaf)
{
    T_SCOPED_DIR(root);
    CHECK(t_scoped_dir_make(&root, "journal-parent-XXXXXX"));
    char alias[PATH_MAX + 10], dir[PATH_MAX + 20];
    snprintf(alias, sizeof alias, "%s/alias", root.path);
    snprintf(dir, sizeof dir, "%s/save", alias);
    CHECK_EQ(symlink(root.path, alias), 0);
    rl_save_mount *m = NULL;
    CHECK_EQ(rl_save_open(dir, RL_SAVE_JOURNALED, &m), 0);
    CHECK_EQ(rl_save_commit(m), 0);
    rl_save_close(m);
    CHECK_EQ(rmdir(dir), 0);
    CHECK_EQ(symlink(root.path, dir), 0);
    CHECK(rl_save_open(dir, RL_SAVE_JOURNALED, &m) != 0);
}

TEST(save_journal_copies_hardlinked_sources_without_changing_backups)
{
    T_SCOPED_DIR(root);
    CHECK(t_scoped_dir_make(&root, "journal-copy-XXXXXX"));
    char dir[PATH_MAX + 8], backup[PATH_MAX + 12], file[PATH_MAX + 16], work[PATH_MAX + 16];
    snprintf(dir, sizeof dir, "%s/save", root.path);
    snprintf(backup, sizeof backup, "%s/backup", root.path);
    snprintf(file, sizeof file, "%s/data", dir);
    CHECK_EQ(mkdir(dir, 0700), 0);
    CHECK(save_byte(backup, 1));
    CHECK_EQ(link(backup, file), 0);
    rl_save_mount *m = NULL;
    CHECK_EQ(rl_save_open(dir, RL_SAVE_JOURNALED, &m), 0);
    snprintf(work, sizeof work, "%s/data", rl_save_root(m));
    CHECK_EQ(load_byte(work), 1);
    CHECK(save_byte(work, 2));
    CHECK_EQ(rl_save_commit(m), 0);
    rl_save_close(m);
    CHECK_EQ(load_byte(file), 2);
    CHECK_EQ(load_byte(backup), 1);
}
#endif

TEST(save_journal_retries_marker_and_each_rename_on_the_same_mount)
{
    T_SCOPED_DIR(root);
    CHECK(t_scoped_dir_make(&root, "journal-retry-XXXXXX"));
    char dir[PATH_MAX + 8], file[PATH_MAX + 16], work[PATH_MAX + 16];
    snprintf(dir, sizeof dir, "%s/save", root.path);
    snprintf(file, sizeof file, "%s/data", dir);
    rl_save_mount *m = NULL;
    CHECK_EQ(rl_save_open(dir, RL_SAVE_JOURNALED, &m), 0);
    snprintf(work, sizeof work, "%s/data", rl_save_root(m));
    CHECK(save_byte(work, 0));
    CHECK_EQ(rl_save_commit(m), 0);
    for (int step = 1; step <= 3; step++) {
        CHECK(save_byte(work, step));
        rl_save_set_fault(-step);
        CHECK_EQ(rl_save_commit(m), ENOSPC);
        CHECK_EQ(load_byte(file), step == 1 ? 0 : step);
        CHECK(save_byte(work, step + 10));
        CHECK_EQ(rl_save_commit(m), 0);
        CHECK_EQ(load_byte(file), step + 10);
    }
    rl_save_close(m);
}

TEST(save_journal_excludes_another_process)
{
    char root[PATH_MAX], dir[PATH_MAX + 8], work[PATH_MAX + 12], lock[PATH_MAX + 12];
    CHECK(t_mkdtemp(root, sizeof root, "save-lock-XXXXXX"));
    snprintf(dir, sizeof dir, "%s/save", root);
    snprintf(work, sizeof work, "%s/.save.work", root);
    snprintf(lock, sizeof lock, "%s/.save.lock", root);
    rl_save_mount *m = NULL;
    int open_result = rl_save_open(dir, RL_SAVE_JOURNALED, &m);
    int status = open_result ? -1 : t_child(other_process, dir, NULL, 0);
    ssize_t sent = open_result ? 0 : 1;
    int work_result = access(work, F_OK);
    if (m)
        rl_save_close(m);
    int reopen = rl_save_open(dir, RL_SAVE_JOURNALED, &m);
    if (!reopen)
        rl_save_close(m);
    rmdir(dir);
    int lock_result = unlink(lock);
    rmdir(root);
    CHECK_EQ(open_result, 0);
    CHECK_EQ(sent, 1);
    CHECK(WIFEXITED(status));
    CHECK_EQ(WEXITSTATUS(status), 0);
    CHECK_EQ(work_result, 0);
    CHECK_EQ(reopen, 0);
    CHECK_EQ(lock_result, 0);
}

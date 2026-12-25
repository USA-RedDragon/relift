#include "runner.h"
#include "save_journal.h"

#include <errno.h>
#if !defined(_WIN32)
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

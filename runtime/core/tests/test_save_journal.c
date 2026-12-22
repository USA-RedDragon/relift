#include "runner.h"
#include "save_journal.h"

#include <errno.h>
#include <sys/wait.h>
#include <unistd.h>

TEST(save_journal_excludes_another_process)
{
    char root[PATH_MAX], dir[PATH_MAX + 8], work[PATH_MAX + 12], lock[PATH_MAX + 12];
    CHECK(t_mkdtemp(root, sizeof root, "save-lock-XXXXXX"));
    snprintf(dir, sizeof dir, "%s/save", root);
    snprintf(work, sizeof work, "%s/.save.work", root);
    snprintf(lock, sizeof lock, "%s/.save.lock", root);
    int go[2];
    CHECK_EQ(pipe(go), 0);
    pid_t child = fork();
    CHECK(child >= 0);
    if (!child) {
        close(go[1]);
        char c;
        if (read(go[0], &c, 1) != 1)
            _exit(1);
        close(go[0]);
        rl_save_mount *m = NULL;
        int e = rl_save_open(dir, RL_SAVE_JOURNALED, &m);
        if (!e) {
            rl_save_close(m);
            _exit(3);
        }
        if (e != EBUSY || rl_save_open(dir, RL_SAVE_DIRECT, &m) != EBUSY)
            _exit(4);
        if (rl_save_open(dir, RL_SAVE_READONLY, &m))
            _exit(5);
        rl_save_close(m);
        _exit(0);
    }
    close(go[0]);
    rl_save_mount *m = NULL;
    int open_result = rl_save_open(dir, RL_SAVE_JOURNALED, &m);
    ssize_t sent = open_result ? 0 : write(go[1], "x", 1);
    close(go[1]);
    int status;
    CHECK_EQ(waitpid(child, &status, 0), child);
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

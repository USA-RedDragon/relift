#ifndef RELIFT_TEST_STOP_REPORT_H
#define RELIFT_TEST_STOP_REPORT_H

#include "runner.h"
#include <dirent.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

#define check_stop_report(trigger, kind, summary) check_report_child(trigger, kind, summary, false)

static void check_report_child(void (*trigger)(void), const char *kind, const char *summary, bool check_abort)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "relift-stop-XXXXXX"));
    pid_t child = fork();
    CHECK(child >= 0);
    if (!child) {
        rl_report_set_dir("");
        if (setenv("RELIFT_REPORT_DIR", dir.path, 1))
            _exit(2);
        trigger();
        _exit(3);
    }
    int status;
    CHECK_EQ(waitpid(child, &status, 0), child);
    if (check_abort) {
        CHECK(WIFSIGNALED(status));
        CHECK_EQ(WTERMSIG(status), SIGABRT);
    } else {
        CHECK(WIFEXITED(status));
        CHECK_EQ(WEXITSTATUS(status), RL_EXIT_SOFTWARE);
    }
    DIR *files = opendir(dir.path);
    CHECK(files != NULL);
    unsigned count = 0;
    struct dirent *entry;
    while ((entry = readdir(files))) {
        if (strncmp(entry->d_name, "relift-stop-", 12) || !strstr(entry->d_name, ".txt"))
            continue;
        char path[PATH_MAX + 256], header[256], text[4096];
        snprintf(path, sizeof path, "%s/%s", dir.path, entry->d_name);
        FILE *f = fopen(path, "rb");
        CHECK(f != NULL);
        text[fread(text, 1, sizeof text - 1, f)] = 0;
        fclose(f);
        snprintf(header, sizeof header, "relift stop report 1\nkind: %s\nsummary: ", kind);
        CHECK(!strncmp(text, header, strlen(header)));
        char *reason = text + strlen(header);
        reason[strcspn(reason, "\n")] = 0;
        CHECK(strstr(reason, summary) != NULL);
        count++;
    }
    closedir(files);
    CHECK_EQ(count, 1);
}

#endif
